// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"


static pthread_mutex_t jyt_stateless_worker_pools_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytStatelessWorkerPool *jyt_stateless_worker_pools = NULL;
static unsigned long jyt_next_stateless_worker_pool_id = 1;
static pthread_mutex_t jyt_stateless_worker_scaler_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_stateless_worker_scaler_cond = PTHREAD_COND_INITIALIZER;
static pthread_t jyt_stateless_worker_scaler_thread;
static int jyt_stateless_worker_scaler_started = 0;
static int jyt_stateless_worker_scaler_stopping = 0;

typedef struct JytNamedJobCompletion JytNamedJobCompletion;

typedef struct JytJobFallbackReceipt {
  unsigned long id;
  int done;
  int accepted;
  int failed;
  char *error;
  JytValue value;
  struct JytJobFallbackReceipt *next;
} JytJobFallbackReceipt;

typedef struct JytJobActiveAttempt {
  unsigned long receipt_id;
  void *deadline;
  int cancel_armed;
  struct JytJobActiveAttempt *next;
} JytJobActiveAttempt;

typedef struct JytJobSlot {
  unsigned long id;
  char *name;
  char *worker_name;
  JytLlvmWorkerFn worker_llvm_fn;
  long cfg_count;
  long cfg_min_workers;
  long cfg_max_workers;
  long cfg_latency_target_ns;
  long cfg_capacity;
  long cfg_scale_interval_ms;
  long cfg_scale_down_idle_ms;
  int creating;
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  JytValue pool;
  JytValue state;
  long max_retries;
  long result_capacity;
  long attempt_timeout_ns;
  long dead_letter_capacity;
  long backoff_ms;
  long max_backoff_ms;
  long idempotency_capacity;
  char *journal_path;
  long journal_compact_after;
  int stopped;
  unsigned long fallback_next_id;
  JytJobFallbackReceipt *fallback_head;
  JytJobActiveAttempt *active_attempts;
  char *partition_name;
  JytWorkerContextFn partition_context_fn;
  void *partition_context;
  JytWorkerContextFreeFn partition_context_free;
  JytLlvmWorkerFn partition_llvm_fn;
  long partition_count;
  pthread_mutex_t *partition_mutexes;
  unsigned long long *partition_enqueued;
  unsigned long long partition_waits;
  unsigned long long partition_wait_max_ns;
  struct JytJobSlot *next;
} JytJobSlot;

struct JytNamedJobCompletion {
  JytJobSlot *job;
  unsigned long receipt_id;
  long attempt;
  long partition_index;
  JytValue payload;
};

static void jyt_named_job_complete(JytValue result, void *context);

static unsigned long long jyt_jobs_cancel_grace_ns(void) {
  const char *env = getenv("JYT_JOBS_CANCEL_GRACE_MS");
  if (!env || !*env) return 5000ULL * 1000000ULL;
  char *end = NULL;
  long ms = strtol(env, &end, 10);
  if (end == env || ms < 0) return 5000ULL * 1000000ULL;
  return (unsigned long long)ms * 1000000ULL;
}

static void jyt_job_active_unlink(JytJobSlot *job, JytJobActiveAttempt *active) {
  if (!job || !active) return;
  pthread_mutex_lock(&job->mutex);
  JytJobActiveAttempt **link = &job->active_attempts;
  while (*link && *link != active) link = &(*link)->next;
  if (*link == active) *link = active->next;
  active->next = NULL;
  pthread_mutex_unlock(&job->mutex);
}

typedef struct {
  JytJobSlot *job;
  JytWorkerContextFn context_fn;
  void *context;
  JytWorkerContextFreeFn context_free;
  JytLlvmWorkerFn llvm_fn;
} JytPartitionWorkerContext;

typedef struct JytNamedJobRetry {
  JytNamedJobCompletion *completion;
  unsigned long long due_ns;
  struct JytNamedJobRetry *next;
} JytNamedJobRetry;

static pthread_mutex_t jyt_named_job_retry_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_named_job_retry_cond = PTHREAD_COND_INITIALIZER;
static pthread_t jyt_named_job_retry_thread;
static JytNamedJobRetry *jyt_named_job_retries = NULL;
static int jyt_named_job_retry_started = 0;
static int jyt_named_job_retry_stopping = 0;

static pthread_mutex_t jyt_named_jobs_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_named_jobs_cond = PTHREAD_COND_INITIALIZER;
static JytJobSlot *jyt_named_jobs = NULL;
static unsigned long jyt_next_named_job_id = 1;

static pthread_mutex_t jyt_jobs_pal_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int jyt_jobs_pal_ready = 0;
static JytValue jyt_jobs_pal_step_fn = {.kind = JYT_NIL};
static JytJobsPalStepFn jyt_jobs_pal_invoker = NULL;

static pthread_mutex_t jyt_jobs_cluster_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int jyt_jobs_cluster_active = 0;
static JytValue jyt_jobs_cluster_hook_fn = {.kind = JYT_NIL};
static _Thread_local int jyt_jobs_cluster_bypass = 0;

static JytValue jyt_jobs_cluster_call(const char *op, JytValue job_desc, JytValue arg1, JytValue arg2);

JYT_RT_INTERNAL unsigned long long jyt_now_ns(void);

static pthread_mutex_t jyt_jobs_test_clock_mutex = PTHREAD_MUTEX_INITIALIZER;
static int jyt_jobs_test_clock_enabled = 0;
static unsigned long long jyt_jobs_test_clock_ns = 0;

static unsigned long long jyt_jobs_now_ns(void) {
  pthread_mutex_lock(&jyt_jobs_test_clock_mutex);
  int enabled = jyt_jobs_test_clock_enabled;
  unsigned long long now = jyt_jobs_test_clock_ns;
  pthread_mutex_unlock(&jyt_jobs_test_clock_mutex);
  return enabled ? now : jyt_now_ns();
}

static int jyt_jobs_test_clock_active(void) {
  pthread_mutex_lock(&jyt_jobs_test_clock_mutex);
  int enabled = jyt_jobs_test_clock_enabled;
  pthread_mutex_unlock(&jyt_jobs_test_clock_mutex);
  return enabled;
}


static JytStatelessWorkerPool *jyt_stateless_worker_pool_find(unsigned long id) {
  JytStatelessWorkerPool *found = NULL;
  pthread_mutex_lock(&jyt_stateless_worker_pools_mutex);
  for (JytStatelessWorkerPool *pool = jyt_stateless_worker_pools; pool; pool = pool->next) {
    if (pool->id == id) { found = pool; break; }
  }
  pthread_mutex_unlock(&jyt_stateless_worker_pools_mutex);
  return found;
}

static unsigned long jyt_stateless_worker_pool_id(JytValue descriptor) {
  if (descriptor.kind != JYT_JSON) {
    jyt_runtime_error("workers operation expects a worker pool");
    jyt_value_release(descriptor);
    return 0;
  }
  JytValue id = jyt_json_get_key(descriptor, "id");
  if (id.kind != JYT_INT || id.as.int_value <= 0) {
    jyt_runtime_error("invalid worker pool descriptor");
    jyt_value_release(id);
    return 0;
  }
  unsigned long out = (unsigned long)id.as.int_value;
  jyt_value_release(id);
  return out;
}

static long jyt_stateless_worker_step(JytValue *wake);

static unsigned long long jyt_workers_now_ns(void) {
  return jyt_jobs_test_clock_active() ? jyt_jobs_now_ns() : jyt_now_ns();
}

static JytValue jyt_stateless_worker_descriptor(JytStatelessWorkerPool *pool) {
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "kind", jyt_string("worker_pool"));
  jyt_json_object_set_take(object, "id", jyt_int((long)pool->id));
  jyt_json_object_set_take(object, "name", jyt_string(pool->name ? pool->name : "worker"));
  jyt_json_object_set_take(object, "workers", jyt_int(pool->worker_count));
  jyt_json_object_set_take(object, "capacity", jyt_int(pool->capacity));
  jyt_json_object_set_take(object, "adaptive", jyt_bool(pool->adaptive));
  return jyt_json_value_take(object);
}

static void jyt_stateless_worker_mark_idle_locked(JytStatelessWorkerPool *pool, long index) {
  if (!pool || index < 0 || index >= pool->max_workers || !pool->live[index]) return;
  if (!pool->idle[index]) {
    pool->idle[index] = 1;
    pool->idle_count++;
  }
}

static long jyt_stateless_worker_take_idle_locked(JytStatelessWorkerPool *pool) {
  if (!pool || pool->idle_count <= 0) return -1;
  for (long i = 0; i < pool->max_workers; i++) {
    if (pool->live[i] && pool->idle[i]) {
      pool->idle[i] = 0;
      pool->idle_count--;
      return i;
    }
  }
  return -1;
}

static long jyt_stateless_worker_spawn_locked(JytStatelessWorkerPool *pool) {
  if (!pool || pool->closed || pool->worker_count >= pool->max_workers) return -1;
  long index = -1;
  for (long i = 0; i < pool->max_workers; i++) {
    if (!pool->live[i]) { index = i; break; }
  }
  if (index < 0) return -1;
  char actor_name[256];
  snprintf(actor_name, sizeof(actor_name), "%s#%llu", pool->name, pool->workers_started + 1ULL);
  JytValue args[2] = { jyt_int((long)pool->id), jyt_int(index) };
  pool->actors[index] = jyt_actor_spawn_record_owned(actor_name, jyt_stateless_worker_step, 0, 2, args);
  if (pool->system_hidden) jyt_actor_mark_system_hidden(pool->actors[index]);
  pool->live[index] = 1;
  pool->idle[index] = 1;
  pool->idle_count++;
  pool->worker_count++;
  pool->workers_started++;
  if (pool->worker_count > pool->peak_workers) pool->peak_workers = pool->worker_count;
  return index;
}

static JytValue jyt_stateless_worker_retire_one_locked(JytStatelessWorkerPool *pool) {
  if (!pool || pool->worker_count <= pool->min_workers) return jyt_nil();
  for (long i = pool->max_workers - 1; i >= 0; i--) {
    if (pool->live[i] && pool->idle[i]) {
      JytValue actor = pool->actors[i];
      pool->actors[i] = jyt_nil();
      pool->live[i] = 0;
      pool->idle[i] = 0;
      if (pool->idle_count > 0) pool->idle_count--;
      pool->worker_count--;
      pool->workers_retired++;
      return actor;
    }
  }
  return jyt_nil();
}

static unsigned long long jyt_stateless_worker_oldest_wait_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || !pool->head) return 0;
  return now >= pool->head->enqueued_ns ? now - pool->head->enqueued_ns : 0;
}

/* A judgement needs a window long enough to hold several items. */
#define JYT_SCALE_WINDOW_MIN_NS 10000000ULL
#define JYT_SCALE_WINDOW_MIN_COMPLETIONS 8ULL
/* Adding a worker must raise throughput by at least 5% to count as helping (.NET hill climbing keeps a change only if it pays). */
#define JYT_SCALE_CLIMB_GAIN 1.05
#define JYT_SCALE_CLIMB_HOLD_NS 500000000ULL

/* The climb test: the scale-up did not pay when throughput after it is under the gain over throughput before it. */
static int jyt_scale_climb_stalled(double throughput_per_s, double climb_from_throughput) {
  return throughput_per_s < climb_from_throughput * JYT_SCALE_CLIMB_GAIN;
}

/* Closes the measuring window when it is long enough: the arrival and completion rates feed Little's law, and the
 * completion rate after a scale-up decides whether that scale-up helped. */
static void jyt_stateless_worker_window_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool->window_start_set || now < pool->window_start_ns) {
    pool->window_start_ns = now;
    pool->window_start_set = 1;
    pool->window_enqueued = pool->enqueued;
    pool->window_completed = pool->completed;
    return;
  }
  unsigned long long span = now - pool->window_start_ns;
  unsigned long long minimum = pool->scale_interval_ns > JYT_SCALE_WINDOW_MIN_NS ? pool->scale_interval_ns : JYT_SCALE_WINDOW_MIN_NS;
  if (span < minimum) return;
  unsigned long long arrived = pool->enqueued - pool->window_enqueued;
  unsigned long long done = pool->completed - pool->window_completed;
  double prev_tp = pool->throughput_per_s;
  pool->arrival_per_s = (double)arrived * 1e9 / (double)span;
  pool->throughput_per_s = (double)done * 1e9 / (double)span;
  pool->last_window_span_ns = span;
  pool->last_window_completed = done;
  if (done > 0 && (prev_tp <= 0.0 || !jyt_scale_climb_stalled(pool->throughput_per_s, prev_tp))) {
    pool->throughput_improved = 1;
  } else {
    pool->throughput_improved = 0;
  }
  if (pool->climb_from_workers > 0 && done >= JYT_SCALE_WINDOW_MIN_COMPLETIONS) {
    if (jyt_scale_climb_stalled(pool->throughput_per_s, pool->climb_from_throughput)) {
      pool->climb_ceiling = pool->worker_count;
      pool->climb_hold_until_ns = now + JYT_SCALE_CLIMB_HOLD_NS;
    }
    pool->climb_from_workers = 0;
  }
  if (pool->climb_ceiling > 0 && now >= pool->climb_hold_until_ns) pool->climb_ceiling = 0;
  pool->window_start_ns = now;
  pool->window_enqueued = pool->enqueued;
  pool->window_completed = pool->completed;
}

static void jyt_stateless_worker_codel_update_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || !pool->adaptive) return;
  if (!pool->head || pool->latency_target_ns == 0) {
    pool->codel_breach_set = 0;
    pool->codel_breach_since_ns = 0;
    return;
  }
  unsigned long long oldest = jyt_stateless_worker_oldest_wait_locked(pool, now);
  if (oldest < pool->latency_target_ns) {
    pool->codel_breach_set = 0;
    pool->codel_breach_since_ns = 0;
    return;
  }
  if (!pool->codel_breach_set || now < pool->codel_breach_since_ns) {
    unsigned long long excess = oldest - pool->latency_target_ns;
    pool->codel_breach_since_ns = now >= excess ? now - excess : 0;
    pool->codel_breach_set = 1;
  }
}

static void jyt_stateless_worker_demand_clear_locked(JytStatelessWorkerPool *pool) {
  pool->demand_head = 0;
  pool->demand_count = 0;
}

static void jyt_stateless_worker_demand_expire_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || pool->demand_count == 0) return;
  long newest_idx = (pool->demand_head + pool->demand_count - 1) % JYT_SCALE_DEMAND_RING_CAP;
  if (now < pool->demand_ring[newest_idx].ts_ns) {
    jyt_stateless_worker_demand_clear_locked(pool);
    return;
  }
  unsigned long long window = pool->scale_down_idle_ns;
  while (pool->demand_count > 0) {
    JytScaleDemandSample *front = &pool->demand_ring[pool->demand_head];
    if (window == 0 || now < front->ts_ns || now - front->ts_ns >= window) {
      pool->demand_head = (pool->demand_head + 1) % JYT_SCALE_DEMAND_RING_CAP;
      pool->demand_count--;
    } else {
      break;
    }
  }
}

static void jyt_stateless_worker_demand_record_locked(JytStatelessWorkerPool *pool, unsigned long long now, long demand) {
  if (!pool || !pool->adaptive) return;
  if (pool->created_ns_set && now < pool->created_ns) {
    pool->created_ns = now;
    pool->last_scale_up_ns = 0;
    jyt_stateless_worker_demand_clear_locked(pool);
  }
  jyt_stateless_worker_demand_expire_locked(pool, now);
  if (demand <= 0 || pool->scale_down_idle_ns == 0) return;
  while (pool->demand_count > 0) {
    long back_idx = (pool->demand_head + pool->demand_count - 1) % JYT_SCALE_DEMAND_RING_CAP;
    if (pool->demand_ring[back_idx].demand <= demand) {
      pool->demand_count--;
    } else {
      break;
    }
  }
  if (pool->demand_count == JYT_SCALE_DEMAND_RING_CAP) {
    long back_idx = (pool->demand_head + pool->demand_count - 1) % JYT_SCALE_DEMAND_RING_CAP;
    pool->demand_ring[back_idx].ts_ns = now;
    pool->demand_ring[back_idx].demand = demand;
    return;
  }
  long push_idx = (pool->demand_head + pool->demand_count) % JYT_SCALE_DEMAND_RING_CAP;
  pool->demand_ring[push_idx].ts_ns = now;
  pool->demand_ring[push_idx].demand = demand;
  pool->demand_count++;
}

static long jyt_stateless_worker_rolling_peak_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || !pool->adaptive) return 0;
  jyt_stateless_worker_demand_expire_locked(pool, now);
  if (pool->demand_count == 0) return 0;
  return pool->demand_ring[pool->demand_head].demand;
}

/* ---- The scaling decision: a plain context in, a decision out ----
 * Everything the decision reads is gathered into JytScaleContext under the pool lock; the policy is a pure
 * function of that context (no pool, no clock, no global), so it can be tested from a table, logged and
 * replayed. The callers apply the decision. */
typedef struct JytScaleContext {
  unsigned long long now_ns;             /* the pool's clock at this decision (the Jobs test clock when set) */
  long workers;                          /* live workers */
  long min_workers;
  long max_workers;
  long queued;
  long active;
  int has_waiting;                       /* an item is at the head of the queue */
  unsigned long long oldest_wait_ns;     /* how long the head item has waited; 0 with none */
  unsigned long long latency_target_ns;
  unsigned long long service_ns;         /* smoothed per-item work */
  double arrival_per_s;                  /* last closed window */
  double throughput_per_s;               /* last closed window; the climb test reads it when the window closes */
  long climb_ceiling;                    /* where an added worker stopped paying; 0: none */
  unsigned long long scale_interval_ns;  /* cooldown between scale events */
  unsigned long long last_scale_ns;      /* 0: no scale event yet */
  unsigned long long scale_down_idle_ns; /* how long the pool must sit idle before a worker retires */
  unsigned long long idle_since_ns;
  int idle_since_set;
  /* CoDel sustained-interval state */
  unsigned long long codel_interval_ns;      /* continuous breach duration required before scale-up (default scale_interval_ns) */
  unsigned long long codel_breach_since_ns;  /* timestamp when oldest_wait_ns continuously crossed >= latency_target_ns */
  int codel_breach_set;
  /* Hog / CPU progress gating */
  unsigned long long window_span_ns;         /* duration of last closed measurement window; 0 if none closed yet */
  unsigned long long delta_completed;        /* completions in last closed measurement window */
  long host_cpus;                            /* host CPU core count; 0 if unknown */
  int throughput_improved;                   /* 1 if last closed window showed >= 5% throughput gain */
  /* Rolling-max demand stabilization window */
  long rolling_peak_demand;                  /* max(active + queued) observed over scale_down_idle_ns; 0 when idle */
  int rolling_window_ready;                  /* 1 once a full scale_down_idle_ns window has elapsed since creation/scale-up */
} JytScaleContext;

/* Which rule spoke. A decision carries the last one to change the outcome and a bit for each that fired. */
typedef enum JytScaleReason {
  JYT_SCALE_NO_CHANGE = 0,   /* nothing fired: keep the current size */
  JYT_SCALE_LATENCY_GROWTH,  /* the head item is older than the target, and its age asks for the most growth */
  JYT_SCALE_BACKLOG_GROWTH,  /* the head item is older than the target, and the backlog asks for at least as much */
  JYT_SCALE_LITTLE_BOUND,    /* Little's law asks for more than the growth */
  JYT_SCALE_CLIMB_CEILING,   /* an added worker raised throughput under 5%: stop at that size for a while */
  JYT_SCALE_SHRINK,          /* demand below workers: step toward max(min_workers, rolling_peak_demand) */
  JYT_SCALE_MIN_CLAMP,
  JYT_SCALE_MAX_CLAMP,
  JYT_SCALE_IDLE_HOLD,       /* a worker would retire, but the pool has not been idle/stabilized long enough */
  JYT_SCALE_COOLDOWN_HOLD,   /* a worker would start or retire, but the last scale event is too recent */
  JYT_SCALE_CODEL_HOLD,      /* queue latency is above target, but has not stayed there for codel_interval_ns */
  JYT_SCALE_HOG_HOLD,        /* active workers made zero completions over a full interval: hold instead of piling on */
  JYT_SCALE_CPU_HOLD,        /* active >= host_cpus without throughput gain: CPU saturated */
  JYT_SCALE_REASON_COUNT
} JytScaleReason;

typedef struct JytScaleDecision {
  long desired_workers;
  int reason;      /* JytScaleReason: the last rule that changed the outcome */
  unsigned fired;  /* bit (1 << JytScaleReason) for every rule that fired */
  int grow;        /* start one worker now */
  int retire;      /* retire one idle worker now */
} JytScaleDecision;

static void jyt_scale_decision_fire(JytScaleDecision *decision, JytScaleReason reason) {
  decision->reason = reason;
  decision->fired |= 1u << reason;
}

/* Hand-written CoDel + hog/CPU progress + rolling-max controller. Pure: reads only *context. */
static JytScaleDecision jyt_scale_default_policy(const JytScaleContext *context) {
  JytScaleDecision decision = { context->workers, JYT_SCALE_NO_CHANGE, 0, 0, 0 };
  long desired = context->workers;
  if (context->has_waiting) {
    unsigned long long oldest = context->oldest_wait_ns;
    if (oldest >= context->latency_target_ns) {
      unsigned long long codel_interval = context->codel_interval_ns;
      int codel_sustained = 1;
      if (codel_interval > 0) {
        codel_sustained = context->codel_breach_set &&
                          context->now_ns >= context->codel_breach_since_ns &&
                          (context->now_ns - context->codel_breach_since_ns) >= codel_interval;
      }
      if (!codel_sustained) {
        jyt_scale_decision_fire(&decision, JYT_SCALE_CODEL_HOLD);
      } else {
        long current = context->workers > 0 ? context->workers : 1;
        long latency_pressure = 1 + (long)(oldest / context->latency_target_ns);
        long backlog_pressure = 1 + (context->queued / current);
        long growth = latency_pressure > backlog_pressure ? latency_pressure : backlog_pressure;
        desired = context->workers + growth;
        jyt_scale_decision_fire(&decision, latency_pressure > backlog_pressure ? JYT_SCALE_LATENCY_GROWTH : JYT_SCALE_BACKLOG_GROWTH);
        /* Little's law: keeping up needs about arrival rate x service time workers busy at once. */
        if (context->service_ns > 0 && context->arrival_per_s > 0) {
          double needed = context->arrival_per_s * (double)context->service_ns / 1e9;
          long little = (long)needed + (needed > (double)(long)needed ? 1 : 0);
          if (little > desired) {
            desired = little;
            jyt_scale_decision_fire(&decision, JYT_SCALE_LITTLE_BOUND);
          }
        }
        if (context->climb_ceiling > 0 && desired > context->climb_ceiling) {
          desired = context->climb_ceiling;
          jyt_scale_decision_fire(&decision, JYT_SCALE_CLIMB_CEILING);
        }
        /* Hog / CPU saturation progress gating: do not pile workers onto a stalled hog or saturated CPU. */
        int hog_stalled = context->active > 0 &&
                          context->window_span_ns > 0 &&
                          context->window_span_ns >= codel_interval &&
                          context->delta_completed == 0;
        int cpu_saturated = context->host_cpus > 0 &&
                            context->active >= context->host_cpus &&
                            !context->throughput_improved;
        if (desired > context->workers && (hog_stalled || cpu_saturated)) {
          desired = context->workers;
          jyt_scale_decision_fire(&decision, hog_stalled ? JYT_SCALE_HOG_HOLD : JYT_SCALE_CPU_HOLD);
        }
      }
    }
  } else if (context->active == 0) {
    long target = context->min_workers;
    if (context->rolling_peak_demand > target) target = context->rolling_peak_demand;
    if (target < desired) {
      desired = target;
      jyt_scale_decision_fire(&decision, JYT_SCALE_SHRINK);
    }
  } else if (context->rolling_window_ready) {
    long target = context->min_workers;
    long peak = context->rolling_peak_demand > context->active ? context->rolling_peak_demand : context->active;
    if (peak > target) target = peak;
    if (target < desired) {
      desired = target;
      jyt_scale_decision_fire(&decision, JYT_SCALE_SHRINK);
    }
  }
  if (desired < context->min_workers) {
    desired = context->min_workers;
    jyt_scale_decision_fire(&decision, JYT_SCALE_MIN_CLAMP);
  } else if (desired > context->workers && desired == context->min_workers && !decision.fired) {
    /* Idle below the minimum: the floor is what asks for the worker. */
    jyt_scale_decision_fire(&decision, JYT_SCALE_MIN_CLAMP);
  }
  if (desired > context->max_workers) {
    desired = context->max_workers;
    jyt_scale_decision_fire(&decision, JYT_SCALE_MAX_CLAMP);
  }
  decision.desired_workers = desired;

  /* One scale event per interval, in either direction. */
  int cooled = context->last_scale_ns == 0 ||
               (context->now_ns >= context->last_scale_ns && context->now_ns - context->last_scale_ns >= context->scale_interval_ns);
  if (desired > context->workers) {
    if (cooled) decision.grow = 1;
    else jyt_scale_decision_fire(&decision, JYT_SCALE_COOLDOWN_HOLD);
  }
  /* Scale-down: retire one idle worker when queued == 0 and workers > desired, respecting stabilization/idle + cooldown. */
  if (context->queued == 0 && context->workers > context->min_workers) {
    if (context->active == 0) {
      if (context->workers <= desired) {
        jyt_scale_decision_fire(&decision, JYT_SCALE_IDLE_HOLD);
      } else if (!context->idle_since_set || context->now_ns < context->idle_since_ns ||
                 context->now_ns - context->idle_since_ns < context->scale_down_idle_ns) {
        if (context->rolling_window_ready && context->rolling_peak_demand > 0) {
          if (!cooled) {
            if (!decision.grow) jyt_scale_decision_fire(&decision, JYT_SCALE_COOLDOWN_HOLD);
          } else {
            decision.retire = 1;
          }
        } else {
          jyt_scale_decision_fire(&decision, JYT_SCALE_IDLE_HOLD);
        }
      } else if (!cooled) {
        if (!decision.grow) jyt_scale_decision_fire(&decision, JYT_SCALE_COOLDOWN_HOLD);
      } else {
        decision.retire = 1;
      }
    } else if (context->rolling_window_ready && context->workers > desired) {
      if (!cooled) {
        if (!decision.grow) jyt_scale_decision_fire(&decision, JYT_SCALE_COOLDOWN_HOLD);
      } else {
        decision.retire = 1;
      }
    }
  }
  return decision;
}

static const char *jyt_scale_reason_name(int reason) {
  switch (reason) {
    case JYT_SCALE_NO_CHANGE: return "none";
    case JYT_SCALE_LATENCY_GROWTH: return "queue_latency";
    case JYT_SCALE_BACKLOG_GROWTH: return "backlog";
    case JYT_SCALE_LITTLE_BOUND: return "littles_law";
    case JYT_SCALE_CLIMB_CEILING: return "throughput_ceiling";
    case JYT_SCALE_SHRINK: return "idle";
    case JYT_SCALE_MIN_CLAMP: return "min_workers";
    case JYT_SCALE_MAX_CLAMP: return "max_workers";
    case JYT_SCALE_IDLE_HOLD: return "idle_hold";
    case JYT_SCALE_COOLDOWN_HOLD: return "cooldown";
    case JYT_SCALE_CODEL_HOLD: return "codel_hold";
    case JYT_SCALE_HOG_HOLD: return "hog_hold";
    case JYT_SCALE_CPU_HOLD: return "cpu_hold";
    default: return "unknown";
  }
}

/* ---- The decision ring: opt-in, one per pool, fixed size, written under the pool lock ----
 * One record per decision. An evaluation that reaches the newest record's decision at the same pool size is
 * counted on that record instead of taking a slot, so the ring holds what changed rather than every enqueue.
 * A full ring overwrites its oldest record. Nothing here allocates: the ring is created when it is enabled. */
typedef struct JytScaleDecisionRecord {
  JytScaleContext context;        /* the first evaluation's inputs, enough to replay the decision */
  JytScaleDecision decision;
  unsigned long long sequence;    /* 1 for the pool's first record; a gap at the front means records were overwritten */
  unsigned long long repeats;     /* later evaluations counted on this record */
  unsigned long long last_now_ns; /* the clock of the latest of them */
} JytScaleDecisionRecord;

typedef struct JytScaleDecisionLog {
  long capacity;
  long count;                /* records held, at most capacity */
  long next;                 /* the slot the next record takes */
  unsigned long long total;  /* records ever written */
  JytScaleDecisionRecord records[];
} JytScaleDecisionLog;

static void jyt_scale_decision_log_record_locked(JytScaleDecisionLog *log, const JytScaleContext *context, const JytScaleDecision *decision) {
  if (log->count > 0) {
    JytScaleDecisionRecord *newest = &log->records[(log->next + log->capacity - 1) % log->capacity];
    if (newest->context.workers == context->workers && newest->decision.desired_workers == decision->desired_workers &&
        newest->decision.reason == decision->reason && newest->decision.fired == decision->fired &&
        newest->decision.grow == decision->grow && newest->decision.retire == decision->retire) {
      newest->repeats++;
      newest->last_now_ns = context->now_ns;
      return;
    }
  }
  JytScaleDecisionRecord *record = &log->records[log->next];
  record->context = *context;
  record->decision = *decision;
  record->sequence = ++log->total;
  record->repeats = 0;
  record->last_now_ns = context->now_ns;
  log->next = (log->next + 1) % log->capacity;
  if (log->count < log->capacity) log->count++;
}

/* Turns the ring on for one pool. The only allocation the log ever makes. A pool keeps its first ring. */
static void jyt_stateless_worker_decision_log_enable(JytStatelessWorkerPool *pool, long capacity) {
  if (!pool || capacity <= 0) return;
  size_t bytes = sizeof(JytScaleDecisionLog) + sizeof(JytScaleDecisionRecord) * (size_t)capacity;
  JytScaleDecisionLog *log = (JytScaleDecisionLog *)jyt_xmalloc(bytes);
  memset(log, 0, bytes);
  log->capacity = capacity;
  pthread_mutex_lock(&pool->mutex);
  if (!pool->decision_log) {
    pool->decision_log = log;
    log = NULL;
  }
  pthread_mutex_unlock(&pool->mutex);
  free(log);
}

/* The ring for status(), oldest record first. Read-only; called under the pool lock like the rest of status. */
static JytValue jyt_scale_decision_log_value_locked(const JytScaleDecisionLog *log) {
  JytJsonArray *array = jyt_json_array_new();
  long first = (log->next + log->capacity - log->count) % log->capacity;
  for (long i = 0; i < log->count; i++) {
    const JytScaleDecisionRecord *record = &log->records[(first + i) % log->capacity];
    const JytScaleContext *context = &record->context;
    JytJsonObject *item = jyt_json_object_new();
    jyt_json_object_set_take(item, "sequence", jyt_int((long)record->sequence));
    jyt_json_object_set_take(item, "clock_ns", jyt_int((long)context->now_ns));
    jyt_json_object_set_take(item, "workers", jyt_int(context->workers));
    jyt_json_object_set_take(item, "min_workers", jyt_int(context->min_workers));
    jyt_json_object_set_take(item, "max_workers", jyt_int(context->max_workers));
    jyt_json_object_set_take(item, "queued", jyt_int(context->queued));
    jyt_json_object_set_take(item, "active", jyt_int(context->active));
    jyt_json_object_set_take(item, "waiting", jyt_bool(context->has_waiting));
    jyt_json_object_set_take(item, "queue_latency_ns", jyt_int((long)context->oldest_wait_ns));
    jyt_json_object_set_take(item, "latency_target_ns", jyt_int((long)context->latency_target_ns));
    jyt_json_object_set_take(item, "service_ns", jyt_int((long)context->service_ns));
    jyt_json_object_set_take(item, "arrival_per_s", jyt_float(context->arrival_per_s));
    jyt_json_object_set_take(item, "throughput_per_s", jyt_float(context->throughput_per_s));
    jyt_json_object_set_take(item, "scaling_ceiling", jyt_int(context->climb_ceiling));
    jyt_json_object_set_take(item, "scale_interval_ns", jyt_int((long)context->scale_interval_ns));
    jyt_json_object_set_take(item, "last_scale_ns", jyt_int((long)context->last_scale_ns));
    jyt_json_object_set_take(item, "scale_down_idle_ns", jyt_int((long)context->scale_down_idle_ns));
    jyt_json_object_set_take(item, "idle_since_ns", jyt_int((long)context->idle_since_ns));
    jyt_json_object_set_take(item, "idle_since_set", jyt_bool(context->idle_since_set));
    jyt_json_object_set_take(item, "desired_workers", jyt_int(record->decision.desired_workers));
    jyt_json_object_set_take(item, "reason", jyt_string(jyt_scale_reason_name(record->decision.reason)));
    JytJsonArray *fired = jyt_json_array_new();
    for (int reason = JYT_SCALE_NO_CHANGE + 1; reason < JYT_SCALE_REASON_COUNT; reason++) {
      if (record->decision.fired & (1u << reason)) jyt_json_array_append_take(fired, jyt_string(jyt_scale_reason_name(reason)));
    }
    jyt_json_object_set_take(item, "fired", jyt_json_array_value_take(fired));
    jyt_json_object_set_take(item, "grow", jyt_bool(record->decision.grow));
    jyt_json_object_set_take(item, "retire", jyt_bool(record->decision.retire));
    jyt_json_object_set_take(item, "repeats", jyt_int((long)record->repeats));
    jyt_json_object_set_take(item, "last_clock_ns", jyt_int((long)record->last_now_ns));
    jyt_json_array_append_take(array, jyt_json_value_take(item));
  }
  return jyt_json_array_value_take(array);
}

/* Every input the policy reads, taken from the pool under its lock. Reads only. */
static void jyt_scale_context_locked(JytStatelessWorkerPool *pool, unsigned long long now, JytScaleContext *context) {
  memset(context, 0, sizeof(*context));
  context->now_ns = now;
  context->workers = pool->worker_count;
  context->min_workers = pool->min_workers;
  context->max_workers = pool->max_workers;
  context->queued = pool->queued;
  context->active = pool->active;
  context->has_waiting = pool->head != NULL;
  context->oldest_wait_ns = jyt_stateless_worker_oldest_wait_locked(pool, now);
  context->latency_target_ns = pool->latency_target_ns;
  context->service_ns = pool->service_ns;
  context->arrival_per_s = pool->arrival_per_s;
  context->throughput_per_s = pool->throughput_per_s;
  context->climb_ceiling = pool->climb_ceiling;
  context->scale_interval_ns = pool->scale_interval_ns;
  context->last_scale_ns = pool->last_scale_ns;
  context->scale_down_idle_ns = pool->scale_down_idle_ns;
  context->idle_since_ns = pool->idle_since_ns;
  context->idle_since_set = pool->idle_since_set;
  context->codel_interval_ns = pool->codel_interval_ns > 0 ? pool->codel_interval_ns : pool->scale_interval_ns;
  context->codel_breach_since_ns = pool->codel_breach_since_ns;
  context->codel_breach_set = pool->codel_breach_set;
  context->window_span_ns = pool->last_window_span_ns;
  context->delta_completed = pool->last_window_completed;
  context->host_cpus = pool->host_cpus;
  context->throughput_improved = pool->throughput_improved;
  context->rolling_peak_demand = jyt_stateless_worker_rolling_peak_locked(pool, now);
  unsigned long long ref_ns = pool->last_scale_up_ns > pool->created_ns ? pool->last_scale_up_ns : pool->created_ns;
  context->rolling_window_ready = (pool->created_ns_set || pool->last_scale_up_ns > 0) &&
                                  pool->scale_down_idle_ns > 0 &&
                                  now >= ref_ns && (now - ref_ns) >= pool->scale_down_idle_ns;
}

static JytScaleDecision jyt_stateless_worker_update_desired_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  JytScaleDecision decision = { 0, JYT_SCALE_NO_CHANGE, 0, 0, 0 };
  if (!pool) return decision;
  if (!pool->adaptive) {
    pool->desired_workers = pool->worker_count;
    decision.desired_workers = pool->worker_count;
    return decision;
  }
  jyt_stateless_worker_window_locked(pool, now);
  jyt_stateless_worker_codel_update_locked(pool, now);
  jyt_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
  JytScaleContext context;
  jyt_scale_context_locked(pool, now, &context);
  decision = jyt_scale_default_policy(&context);
  pool->desired_workers = decision.desired_workers;
  if (pool->decision_log) jyt_scale_decision_log_record_locked(pool->decision_log, &context, &decision);
  return decision;
}

static long jyt_stateless_worker_maybe_scale_up_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  JytScaleDecision decision = jyt_stateless_worker_update_desired_locked(pool, now);
  if (!pool || !pool->adaptive || !decision.grow) return -1;
  long before = pool->worker_count;
  long index = jyt_stateless_worker_spawn_locked(pool);
  if (index >= 0) {
    if (pool->climb_from_workers == 0 && pool->throughput_per_s > 0) {
      pool->climb_from_workers = before;
      pool->climb_from_throughput = pool->throughput_per_s;
    }
    pool->scale_up_events++;
    pool->last_scale_ns = now;
    pool->last_scale_up_ns = now;
    pool->last_scale_direction = 1;
    pool->window_start_ns = now;
    pool->window_start_set = 1;
    pool->window_enqueued = pool->enqueued;
    pool->window_completed = pool->completed;
    jyt_stateless_worker_demand_record_locked(pool, now, pool->worker_count);
  }
  return index;
}

static JytValue jyt_stateless_worker_maybe_scale_down_locked(JytStatelessWorkerPool *pool, unsigned long long now) {
  JytScaleDecision decision = jyt_stateless_worker_update_desired_locked(pool, now);
  if (!pool || !pool->adaptive || pool->queued != 0 || pool->worker_count <= pool->min_workers) return jyt_nil();
  if (pool->active == 0 && !pool->idle_since_set) {
    pool->idle_since_ns = now;
    pool->idle_since_set = 1;
    return jyt_nil();
  }
  if (!decision.retire) return jyt_nil();
  JytValue actor = jyt_stateless_worker_retire_one_locked(pool);
  if (actor.kind != JYT_NIL) {
    pool->scale_down_events++;
    pool->last_scale_ns = now;
    pool->last_scale_direction = -1;
    if (pool->active == 0) {
      pool->idle_since_ns = now;
      pool->idle_since_set = 1;
    }
  }
  return actor;
}

static void jyt_stateless_worker_scaler_signal(void) {
  pthread_mutex_lock(&jyt_stateless_worker_scaler_mutex);
  pthread_cond_broadcast(&jyt_stateless_worker_scaler_cond);
  pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
}

static void jyt_stateless_worker_scaler_timespec(unsigned long long delay_ns, struct timespec *deadline) {
  clock_gettime(CLOCK_REALTIME, deadline);
  deadline->tv_sec += (time_t)(delay_ns / 1000000000ULL);
  deadline->tv_nsec += (long)(delay_ns % 1000000000ULL);
  if (deadline->tv_nsec >= 1000000000L) {
    deadline->tv_sec += deadline->tv_nsec / 1000000000L;
    deadline->tv_nsec %= 1000000000L;
  }
}

static void jyt_stateless_worker_scaler_tick(void) {
  pthread_mutex_lock(&jyt_stateless_worker_pools_mutex);
  JytStatelessWorkerPool *pool = jyt_stateless_worker_pools;
  pthread_mutex_unlock(&jyt_stateless_worker_pools_mutex);
  while (pool) {
    JytValue wake_actor = jyt_nil();
    JytValue retired_actor = jyt_nil();
    pthread_mutex_lock(&pool->mutex);
    if (pool->adaptive && !pool->closed) {
      unsigned long long now = jyt_workers_now_ns();
      long wake_index = jyt_stateless_worker_maybe_scale_up_locked(pool, now);
      if (wake_index >= 0) wake_actor = jyt_value_clone(pool->actors[wake_index]);
      retired_actor = jyt_stateless_worker_maybe_scale_down_locked(pool, now);
    }
    pthread_mutex_unlock(&pool->mutex);
    if (wake_actor.kind != JYT_NIL) jyt_actor_send_move_value(wake_actor, jyt_bool(1));
    if (retired_actor.kind != JYT_NIL) jyt_actor_stop_value(retired_actor);
    pool = pool->next;
  }
}

static void *jyt_stateless_worker_scaler_main(void *unused) {
  (void)unused;
  pthread_mutex_lock(&jyt_stateless_worker_scaler_mutex);
  while (!jyt_stateless_worker_scaler_stopping) {
    if (jyt_jobs_test_clock_active()) {
      pthread_cond_wait(&jyt_stateless_worker_scaler_cond, &jyt_stateless_worker_scaler_mutex);
    } else {
      struct timespec deadline;
      jyt_stateless_worker_scaler_timespec(10000000ULL, &deadline);
      pthread_cond_timedwait(&jyt_stateless_worker_scaler_cond, &jyt_stateless_worker_scaler_mutex, &deadline);
    }
    if (jyt_stateless_worker_scaler_stopping) break;
    pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
    jyt_stateless_worker_scaler_tick();
    pthread_mutex_lock(&jyt_stateless_worker_scaler_mutex);
  }
  pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
  return NULL;
}

static int jyt_stateless_worker_scaler_start(void) {
  pthread_mutex_lock(&jyt_stateless_worker_scaler_mutex);
  if (!jyt_stateless_worker_scaler_started) {
    jyt_stateless_worker_scaler_stopping = 0;
    if (pthread_create(&jyt_stateless_worker_scaler_thread, NULL, jyt_stateless_worker_scaler_main, NULL) != 0) {
      pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
      return 0;
    }
    jyt_stateless_worker_scaler_started = 1;
  }
  pthread_cond_broadcast(&jyt_stateless_worker_scaler_cond);
  pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
  return 1;
}

JYT_RT_INTERNAL void jyt_stateless_worker_scaler_shutdown(void) {
  pthread_mutex_lock(&jyt_stateless_worker_scaler_mutex);
  if (!jyt_stateless_worker_scaler_started) {
    jyt_stateless_worker_scaler_stopping = 1;
    pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
    return;
  }
  jyt_stateless_worker_scaler_stopping = 1;
  pthread_cond_broadcast(&jyt_stateless_worker_scaler_cond);
  pthread_mutex_unlock(&jyt_stateless_worker_scaler_mutex);
  pthread_join(jyt_stateless_worker_scaler_thread, NULL);
  jyt_stateless_worker_scaler_started = 0;
}

/* One pool task as its own unit of work. Kept out of the worker loop for the setjmp rule. */
static JytValue jyt_worker_task_run_contained(JytStatelessWorkerPool *pool, JytWorkerTask *task) {
  JytValue *volatile boxed = NULL;
  void *volatile deadline = NULL;
  JytJobSlot *volatile active_job = NULL;
  JytJobActiveAttempt active_attempt;
  memset(&active_attempt, 0, sizeof(active_attempt));
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    if (boxed) { jyt_llvm_release_value_ptr(boxed); boxed = NULL; }
    jyt_runtime_recovery_pop(&recovery, 1);
    if (active_job) { jyt_job_active_unlink(active_job, &active_attempt); active_job = NULL; }
    jyt_unit_deadline_end(deadline);
    if (jyt_unit_failed_reason == JYT_UNIT_REASON_TIMEOUT) {
      jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
      return jyt_result_error_cstr("timeout", "timeout");
    }
    if (jyt_unit_failed_reason == JYT_UNIT_REASON_CANCELLED) {
      jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
      return jyt_result_error_cstr("cancelled", "cancelled");
    }
    if (jyt_runtime_error_silence_depth == 0) {
      fprintf(stderr, "hey: worker task stopped by a runtime error; failing this attempt\n");
      fflush(stderr);
    }
    /* The attempt's error is the failure reason, "<kind>: <message>", with the kind as its code. */
    char *reason = jyt_runtime_failure_reason();
    JytValue failed = jyt_result_error_cstr(jyt_failure_kind_name(jyt_runtime_last_failure_kind()), reason);
    free(reason);
    return failed;
  }
  JytValue execution_result = jyt_nil();
  void *task_region = jyt_region_push_turn();
  if (task->completion == jyt_named_job_complete && task->completion_context) {
    JytNamedJobCompletion *comp = (JytNamedJobCompletion *)task->completion_context;
    deadline = jyt_unit_deadline_begin_cancelable(pool->attempt_timeout_ns);
    if (comp->job && deadline) {
      active_attempt.receipt_id = comp->receipt_id;
      active_attempt.deadline = deadline;
      active_attempt.cancel_armed = 0;
      pthread_mutex_lock(&comp->job->mutex);
      active_attempt.next = comp->job->active_attempts;
      comp->job->active_attempts = &active_attempt;
      active_job = comp->job;
      if (__atomic_load_n(&comp->job->stopped, __ATOMIC_ACQUIRE) != 0) {
        active_attempt.cancel_armed = 1;
        jyt_unit_deadline_arm_cancel_after(deadline, jyt_jobs_cancel_grace_ns(), JYT_UNIT_REASON_CANCELLED);
      }
      pthread_mutex_unlock(&comp->job->mutex);
    }
  } else if (pool->attempt_timeout_ns) {
    deadline = jyt_unit_deadline_begin(pool->attempt_timeout_ns);
  }
  if (pool->llvm_fn) {
    boxed = jyt_llvm_box_value(task->message);
    task->message = jyt_nil();
    JytValue *result = pool->llvm_fn(boxed);
    jyt_llvm_release_value_ptr(boxed);
    boxed = NULL;
    if (result) {
      execution_result = task->completion ? jyt_region_promote_value(*result) : jyt_nil();
      jyt_llvm_release_value_ptr(result);
    }
  } else if (pool->context_fn) {
    JytValue message = task->message;
    task->message = jyt_nil();
    JytValue raw_res = pool->context_fn(message, pool->context);
    if (task->completion) {
      execution_result = jyt_region_promote_value(raw_res);
    }
    jyt_value_release(raw_res);
  } else {
    jyt_value_release(task->message);
    task->message = jyt_nil();
  }
  if (active_job) { jyt_job_active_unlink(active_job, &active_attempt); active_job = NULL; }
  jyt_unit_deadline_end(deadline);
  jyt_region_pop_turn(task_region);
  jyt_runtime_recovery_pop(&recovery, 0);
  return execution_result;
}

static long jyt_stateless_worker_step(JytValue *wake) {
  jyt_llvm_release_value_ptr(wake);
  JytActor *self = jyt_current_actor;
  JytValue pool_id_value = jyt_current_actor_arg_clone(0);
  JytValue index_value = jyt_current_actor_arg_clone(1);
  unsigned long pool_id = pool_id_value.kind == JYT_INT && pool_id_value.as.int_value > 0 ? (unsigned long)pool_id_value.as.int_value : 0;
  long index = index_value.kind == JYT_INT ? index_value.as.int_value : -1;
  jyt_value_release(pool_id_value);
  jyt_value_release(index_value);
  JytStatelessWorkerPool *pool = jyt_stateless_worker_pool_find(pool_id);
  if (!pool) return 1;

  JytWorkerTask *task = NULL;
  pthread_mutex_lock(&pool->mutex);
  if (index < 0 || index >= pool->max_workers || !pool->live[index]) {
    pthread_mutex_unlock(&pool->mutex);
    return 1;
  }
  if (!pool->closed && pool->head) {
    task = pool->head;
    pool->head = task->next;
    if (!pool->head) pool->tail = NULL;
    if (pool->queued > 0) pool->queued--;
    pool->active++;
    pool->started++;
    pool->idle_since_set = 0;
    unsigned long long now = jyt_workers_now_ns();
    jyt_stateless_worker_codel_update_locked(pool, now);
    jyt_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
    unsigned long long queue_wait_ns = now >= task->enqueued_ns ? now - task->enqueued_ns : 0;
    pool->queue_wait_total_ns += queue_wait_ns;
    if (queue_wait_ns > pool->queue_wait_max_ns) pool->queue_wait_max_ns = queue_wait_ns;
  } else {
    jyt_stateless_worker_mark_idle_locked(pool, index);
  }
  pthread_mutex_unlock(&pool->mutex);
  if (!task) return 1;

  unsigned long long service_started = jyt_now_ns();
  JytValue execution_result = jyt_worker_task_run_contained(pool, task);
  unsigned long long service_took = jyt_now_ns() - service_started;
  if (task->completion) task->completion(execution_result, task->completion_context);
  else jyt_value_release(execution_result);
  free(task);

  int continue_work = 0;
  long scale_wake_index = -1;
  JytValue scale_wake_actor = jyt_nil();
  pthread_mutex_lock(&pool->mutex);
  if (pool->active > 0) pool->active--;
  pool->completed++;
  if (pool->last_window_completed == 0) pool->last_window_completed = 1;
  pool->service_ns = pool->service_ns == 0 ? service_took : (pool->service_ns * 7ULL + service_took) / 8ULL;
  unsigned long long done_now = jyt_workers_now_ns();
  jyt_stateless_worker_demand_record_locked(pool, done_now, pool->active + pool->queued);
  if (!pool->closed && pool->head) {
    continue_work = 1;
    scale_wake_index = jyt_stateless_worker_maybe_scale_up_locked(pool, done_now);
    if (scale_wake_index >= 0) scale_wake_actor = jyt_value_clone(pool->actors[scale_wake_index]);
  } else {
    jyt_stateless_worker_codel_update_locked(pool, done_now);
    jyt_stateless_worker_mark_idle_locked(pool, index);
    if (pool->active == 0 && pool->queued == 0 && !pool->idle_since_set) {
      pool->idle_since_ns = done_now;
      pool->idle_since_set = 1;
    }
  }
  pthread_mutex_unlock(&pool->mutex);
  if (scale_wake_actor.kind != JYT_NIL) jyt_actor_send_move_value(scale_wake_actor, jyt_bool(1));
  if (pool->adaptive) jyt_stateless_worker_scaler_signal();
  if (continue_work) {
    JytValue me = jyt_actor_value(self);
    jyt_actor_send_move_value(me, jyt_bool(1));
    jyt_value_release(me);
  }
  return 1;
}

/* count is a fixed size; the scaling bounds and target describe a pool that sizes itself. Mixing them is refused. */
static int jyt_pool_size_check(const char *constructor, long count, long min_workers, long max_workers, long latency_target_ns,
                               long scale_interval_ms, long scale_down_idle_ms) {
  char message[256];
  if (count > 0 && (min_workers > 0 || max_workers > 0 || latency_target_ns > 0 || scale_interval_ms > 0 || scale_down_idle_ms > 0)) {
    snprintf(message, sizeof(message), "%s count is a fixed size and cannot be combined with min_workers, max_workers, latency_target_ns, scale_interval_ms or scale_down_idle_ms", constructor);
    jyt_runtime_error(message);
    return 0;
  }
  if (min_workers > 0 && max_workers > 0 && max_workers < min_workers) {
    snprintf(message, sizeof(message), "%s max_workers must be at least min_workers, got %ld and %ld", constructor, max_workers, min_workers);
    jyt_runtime_error(message);
    return 0;
  }
  return 1;
}

/* cost_index names the calibrated cost of one item of this kind; the automatic latency target is 100 times it (design 7c). */
static JytValue jyt_workers_create_common(const char *name, JytWorkerContextFn context_fn, void *context, JytWorkerContextFreeFn context_free, JytLlvmWorkerFn llvm_fn,
                                          long count, long min_workers, long max_workers, long latency_target_ns, long capacity, int cost_index,
                                          long scale_interval_ms, long scale_down_idle_ms) {
  int adaptive = count <= 0;
  int automatic_target = latency_target_ns <= 0;
  if (adaptive) {
    if (min_workers <= 0) min_workers = 1;
    if (max_workers <= 0) max_workers = (long)jyt_default_worker_count();
    if (max_workers < min_workers) max_workers = min_workers;
    if (automatic_target) latency_target_ns = 100L * jyt_cost_ns(cost_index);
    count = min_workers;
  } else {
    min_workers = count;
    max_workers = count;
    latency_target_ns = 0;
  }
  if (capacity <= 0) capacity = max_workers * 64;
  if (capacity < max_workers) capacity = max_workers;

  JytStatelessWorkerPool *pool = (JytStatelessWorkerPool *)jyt_xmalloc(sizeof(JytStatelessWorkerPool));
  memset(pool, 0, sizeof(*pool));
  pthread_mutex_lock(&jyt_stateless_worker_pools_mutex);
  pool->id = jyt_next_stateless_worker_pool_id++;
  pthread_mutex_unlock(&jyt_stateless_worker_pools_mutex);
  pool->name = jyt_strdup(name ? name : "worker");
  pthread_mutex_init(&pool->mutex, NULL);
  pool->context_fn = context_fn;
  pool->context = context;
  pool->context_free = context_free;
  pool->llvm_fn = llvm_fn;
  pool->min_workers = min_workers;
  pool->max_workers = max_workers;
  pool->desired_workers = count;
  pool->capacity = capacity;
  pool->adaptive = adaptive;
  pool->latency_target_ns = (unsigned long long)latency_target_ns;
  pool->latency_target_automatic = adaptive && automatic_target;
  if (scale_interval_ms > 0) {
    pool->scale_interval_ns = (unsigned long long)scale_interval_ms * 1000000ULL;
  } else {
    pool->scale_interval_ns = pool->latency_target_ns / 2ULL;
    if (pool->scale_interval_ns < 1000000ULL) pool->scale_interval_ns = 1000000ULL;
    if (pool->scale_interval_ns > 250000000ULL) pool->scale_interval_ns = 250000000ULL;
  }
  pool->codel_interval_ns = pool->scale_interval_ns;
  if (scale_down_idle_ms > 0) {
    pool->scale_down_idle_ns = (unsigned long long)scale_down_idle_ms * 1000000ULL;
  } else {
    pool->scale_down_idle_ns = pool->latency_target_ns * 4ULL;
    if (pool->scale_down_idle_ns < 100000000ULL) pool->scale_down_idle_ns = 100000000ULL;
    if (pool->scale_down_idle_ns > 5000000000ULL) pool->scale_down_idle_ns = 5000000000ULL;
  }
  pool->host_cpus = (long)jyt_default_worker_count();
  pool->created_ns = jyt_workers_now_ns();
  pool->created_ns_set = 1;
  pool->actors = (JytValue *)jyt_xmalloc(sizeof(JytValue) * (size_t)max_workers);
  pool->live = (unsigned char *)calloc((size_t)max_workers, 1);
  pool->idle = (unsigned char *)calloc((size_t)max_workers, 1);
  if (!pool->live || !pool->idle) abort();
  for (long i = 0; i < max_workers; i++) pool->actors[i] = jyt_nil();
  for (long i = 0; i < count; i++) jyt_stateless_worker_spawn_locked(pool);
  pool->desired_workers = pool->worker_count;
  pthread_mutex_lock(&jyt_stateless_worker_pools_mutex);
  pool->next = jyt_stateless_worker_pools;
  jyt_stateless_worker_pools = pool;
  pthread_mutex_unlock(&jyt_stateless_worker_pools_mutex);
  if (pool->adaptive && !jyt_stateless_worker_scaler_start()) {
    jyt_runtime_error("could not start adaptive worker scaler");
  }
  return jyt_stateless_worker_descriptor(pool);
}


static int jyt_descriptor_kind_is(JytValue descriptor, const char *expected) {
  if (descriptor.kind != JYT_JSON) return 0;
  JytValue kind = jyt_json_get_key_borrowed(&descriptor, "kind");
  int matches = kind.kind == JYT_STRING && jyt_string_value_compare_cstr(&kind, expected) == 0;
  jyt_value_release(kind);
  return matches;
}

JYT_RT_INTERNAL JytValue jyt_workers_enqueue_internal(JytValue descriptor, JytValue message,
                                             JytWorkerTaskCompletionFn completion,
                                             JytWorkerTaskCancelFn cancel,
                                             void *completion_context) {
  jyt_outbox_flush();
  unsigned long id = jyt_stateless_worker_pool_id(descriptor);
  JytStatelessWorkerPool *pool = jyt_stateless_worker_pool_find(id);
  if (!pool) { jyt_value_release(message); return jyt_bool(0); }

  JytWorkerTask *task = NULL;
  long wake_index = -1;
  long scale_wake_index = -1;
  JytValue wake_actor = jyt_nil();
  JytValue scale_wake_actor = jyt_nil();
  pthread_mutex_lock(&pool->mutex);
  if (pool->closed || pool->queued >= pool->capacity) {
    pool->rejected++;
  } else {
    unsigned long long now = jyt_workers_now_ns();
    int waking_from_idle = pool->idle_since_set || (pool->active == 0 && pool->queued == 0);
    task = (JytWorkerTask *)jyt_xmalloc(sizeof(JytWorkerTask));
    /* I5 (b): thread handoff -- this message is read by a pool worker. See jyt_actor_enqueue_take. */
    task->message = jyt_value_isolate_owned(message);
    task->enqueued_ns = now;
    task->completion = completion;
    task->cancel = cancel;
    task->completion_context = completion_context;
    task->next = NULL;
    if (pool->tail) pool->tail->next = task;
    else pool->head = task;
    pool->tail = task;
    pool->queued++;
    pool->enqueued++;
    pool->idle_since_set = 0;
    if (waking_from_idle) {
      pool->window_start_ns = now;
      pool->window_start_set = 1;
      pool->window_enqueued = pool->enqueued - 1;
      pool->window_completed = pool->completed;
      pool->last_window_span_ns = 0;
      pool->last_window_completed = 0;
    }
    jyt_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
    scale_wake_index = jyt_stateless_worker_maybe_scale_up_locked(pool, now);
    wake_index = jyt_stateless_worker_take_idle_locked(pool);
    if (wake_index >= 0) wake_actor = jyt_value_clone(pool->actors[wake_index]);
    if (scale_wake_index >= 0 && scale_wake_index != wake_index) scale_wake_actor = jyt_value_clone(pool->actors[scale_wake_index]);
  }
  pthread_mutex_unlock(&pool->mutex);

  if (!task) {
    jyt_value_release(message);
    return jyt_bool(0);
  }
  if (wake_actor.kind != JYT_NIL) jyt_actor_send_move_value(wake_actor, jyt_bool(1));
  if (scale_wake_actor.kind != JYT_NIL) jyt_actor_send_move_value(scale_wake_actor, jyt_bool(1));
  if (pool->adaptive) jyt_stateless_worker_scaler_signal();
  return jyt_bool(1);
}

JytValue jyt_workers_enqueue_builtin(JytValue descriptor, JytValue message) {
  if (jyt_descriptor_kind_is(descriptor, "job") || descriptor.kind == JYT_STRING) {
    return jyt_jobs_named_enqueue_builtin(descriptor, message);
  }
  return jyt_workers_enqueue_internal(descriptor, message, NULL, NULL, NULL);
}

JytValue jyt_workers_status_builtin(JytValue descriptor) {
  if (jyt_descriptor_kind_is(descriptor, "job")) return jyt_jobs_named_status_builtin(descriptor);
  unsigned long id = jyt_stateless_worker_pool_id(descriptor);
  JytStatelessWorkerPool *pool = jyt_stateless_worker_pool_find(id);
  if (!pool) return jyt_nil();
  JytJsonObject *out = jyt_json_object_new();
  long scale_wake_index = -1;
  JytValue scale_wake_actor = jyt_nil();
  JytValue retired_actor = jyt_nil();
  pthread_mutex_lock(&pool->mutex);
  unsigned long long now = jyt_workers_now_ns();
  scale_wake_index = jyt_stateless_worker_maybe_scale_up_locked(pool, now);
  if (scale_wake_index >= 0) scale_wake_actor = jyt_value_clone(pool->actors[scale_wake_index]);
  retired_actor = jyt_stateless_worker_maybe_scale_down_locked(pool, now);
  unsigned long long oldest_wait_ns = jyt_stateless_worker_oldest_wait_locked(pool, now);
  const char *last_scale_reason = pool->last_scale_direction > 0 ? "queue_latency" : (pool->last_scale_direction < 0 ? "idle" : "none");
  jyt_json_object_set_take(out, "kind", jyt_string("worker_pool_status"));
  jyt_json_object_set_take(out, "name", jyt_string(pool->name));
  jyt_json_object_set_take(out, "workers", jyt_int(pool->worker_count));
  jyt_json_object_set_take(out, "current_workers", jyt_int(pool->worker_count));
  jyt_json_object_set_take(out, "desired_workers", jyt_int(pool->desired_workers));
  jyt_json_object_set_take(out, "min_workers", jyt_int(pool->min_workers));
  jyt_json_object_set_take(out, "max_workers", jyt_int(pool->max_workers));
  jyt_json_object_set_take(out, "peak_workers", jyt_int(pool->peak_workers));
  jyt_json_object_set_take(out, "adaptive", jyt_bool(pool->adaptive));
  jyt_json_object_set_take(out, "latency_target_ns", jyt_int((long)pool->latency_target_ns));
  jyt_json_object_set_take(out, "latency_target", jyt_string(!pool->adaptive ? "none" : (pool->latency_target_automatic ? "automatic" : "set")));
  jyt_json_object_set_take(out, "scale_interval_ns", jyt_int((long)pool->scale_interval_ns));
  jyt_json_object_set_take(out, "scale_down_idle_ns", jyt_int((long)pool->scale_down_idle_ns));
  jyt_json_object_set_take(out, "service_ns", jyt_int((long)pool->service_ns));
  jyt_json_object_set_take(out, "arrival_per_s", jyt_int((long)pool->arrival_per_s));
  jyt_json_object_set_take(out, "throughput_per_s", jyt_int((long)pool->throughput_per_s));
  jyt_json_object_set_take(out, "scaling_ceiling", jyt_int(pool->climb_ceiling));
  jyt_json_object_set_take(out, "scale_up_events", jyt_int((long)pool->scale_up_events));
  jyt_json_object_set_take(out, "scale_down_events", jyt_int((long)pool->scale_down_events));
  jyt_json_object_set_take(out, "workers_started", jyt_int((long)pool->workers_started));
  jyt_json_object_set_take(out, "workers_retired", jyt_int((long)pool->workers_retired));
  jyt_json_object_set_take(out, "last_scale_reason", jyt_string(last_scale_reason));
  jyt_json_object_set_take(out, "capacity", jyt_int(pool->capacity));
  jyt_json_object_set_take(out, "queued", jyt_int(pool->queued));
  jyt_json_object_set_take(out, "active", jyt_int(pool->active));
  jyt_json_object_set_take(out, "idle", jyt_int(pool->idle_count));
  jyt_json_object_set_take(out, "enqueued", jyt_int((long)pool->enqueued));
  jyt_json_object_set_take(out, "started", jyt_int((long)pool->started));
  jyt_json_object_set_take(out, "completed", jyt_int((long)pool->completed));
  jyt_json_object_set_take(out, "rejected", jyt_int((long)pool->rejected));
  jyt_json_object_set_take(out, "queue_latency_ns", jyt_int((long)oldest_wait_ns));
  jyt_json_object_set_take(out, "queue_wait_avg_ns", jyt_int(pool->started > 0 ? (long)(pool->queue_wait_total_ns / pool->started) : 0));
  jyt_json_object_set_take(out, "queue_wait_max_ns", jyt_int((long)pool->queue_wait_max_ns));
  jyt_json_object_set_take(out, "closed", jyt_bool(pool->closed));
  /* Added only for a pool that keeps the ring, so every other pool's status is what it was. */
  if (pool->decision_log) jyt_json_object_set_take(out, "scale_decisions", jyt_scale_decision_log_value_locked(pool->decision_log));
  pthread_mutex_unlock(&pool->mutex);
  if (scale_wake_actor.kind != JYT_NIL) jyt_actor_send_move_value(scale_wake_actor, jyt_bool(1));
  if (retired_actor.kind != JYT_NIL) jyt_actor_stop_value(retired_actor);
  return jyt_json_value_take(out);
}

JytValue jyt_workers_stop_builtin(JytValue descriptor) {
  if (jyt_descriptor_kind_is(descriptor, "job")) return jyt_jobs_named_stop_builtin(descriptor);
  unsigned long id = jyt_stateless_worker_pool_id(descriptor);
  JytStatelessWorkerPool *pool = jyt_stateless_worker_pool_find(id);
  if (!pool) return jyt_bool(0);
  JytValue *actors = (JytValue *)jyt_xmalloc(sizeof(JytValue) * (size_t)pool->max_workers);
  long actor_count = 0;
  pthread_mutex_lock(&pool->mutex);
  pool->closed = 1;
  JytWorkerTask *task = pool->head;
  pool->head = NULL;
  pool->tail = NULL;
  pool->queued = 0;
  for (long i = 0; i < pool->max_workers; i++) {
    if (pool->live[i]) {
      actors[actor_count++] = pool->actors[i];
      pool->actors[i] = jyt_nil();
      pool->live[i] = 0;
      pool->idle[i] = 0;
    }
  }
  pool->worker_count = 0;
  pool->desired_workers = 0;
  pool->idle_count = 0;
  pthread_mutex_unlock(&pool->mutex);
  while (task) {
    JytWorkerTask *next = task->next;
    jyt_value_release(task->message);
    if (task->cancel) task->cancel(task->completion_context);
    free(task);
    task = next;
  }
  for (long i = 0; i < actor_count; i++) jyt_actor_stop_value(actors[i]);
  free(actors);
  if (pool->adaptive) jyt_stateless_worker_scaler_signal();
  return jyt_bool(1);
}

JytValue *jyt_llvm_workers_enqueue_value(JytValue *pool, JytValue *message) {
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(message);  /* falsification-site jobs-workers-enqueue-payload -- the site `Job.enqueue(x)` actually reaches on the self-hosted lane */
  return jyt_llvm_box_value(jyt_workers_enqueue_builtin(pool ? jyt_value_clone(*pool) : jyt_nil(), message ? jyt_value_clone(*message) : jyt_nil()));
}
JytValue *jyt_llvm_workers_status_value(JytValue *pool) {
  return jyt_llvm_box_value(jyt_workers_status_builtin(pool ? jyt_value_clone(*pool) : jyt_nil()));
}
JytValue *jyt_llvm_workers_stop_value(JytValue *pool) {
  return jyt_llvm_box_value(jyt_workers_stop_builtin(pool ? jyt_value_clone(*pool) : jyt_nil()));
}

int jyt_jobs_pal_is_registered(void) {
  return atomic_load_explicit(&jyt_jobs_pal_ready, memory_order_acquire);
}

JytValue jyt_jobs_pal_register_with_invoker(JytValue step_fn, JytJobsPalStepFn invoker) {
  if (atomic_load_explicit(&jyt_jobs_pal_ready, memory_order_acquire)) return jyt_bool(1);
  pthread_mutex_lock(&jyt_jobs_pal_mutex);
  if (!atomic_load_explicit(&jyt_jobs_pal_ready, memory_order_relaxed)) {
    jyt_value_release(jyt_jobs_pal_step_fn);
    jyt_jobs_pal_step_fn = jyt_value_copy_isolated(step_fn);
    jyt_jobs_pal_invoker = invoker;
    atomic_store_explicit(&jyt_jobs_pal_ready, 1, memory_order_release);
  }
  pthread_mutex_unlock(&jyt_jobs_pal_mutex);
  return jyt_bool(1);
}

static JytValue jyt_jobs_pal_compiled_invoker(JytValue step_fn, JytValue *op, JytValue *state, JytValue *arg) {
  if (step_fn.kind != JYT_CALLABLE || !step_fn.as.callable_value || !step_fn.as.callable_value->entry)
    return jyt_nil();
  JytValue *argv[] = {
    jyt_llvm_box_value(op ? *op : jyt_nil()),
    jyt_llvm_box_value(state ? *state : jyt_nil()),
    jyt_llvm_box_value(arg ? *arg : jyt_nil()),
  };
  if (op) *op = jyt_nil();
  if (state) *state = jyt_nil();
  if (arg) *arg = jyt_nil();
  JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&step_fn, argv, 3);
  return jyt_runtime_take_boxed_value(boxed, jyt_nil());
}

JytValue *jyt_llvm_jobs_pal_register_value(JytValue *step_fn) {
  return jyt_llvm_box_value(jyt_jobs_pal_register_with_invoker(step_fn ? *step_fn : jyt_nil(), jyt_jobs_pal_compiled_invoker));
}

static JytValue jyt_jobs_pal_step_locked(JytJobSlot *slot, const char *op, JytValue arg) {
  JytValue op_val = jyt_string(op);
  JytValue cur_state = slot->state;
  slot->state = jyt_nil();
  JytRegionSuspend saved_region = jyt_region_suspend_begin();
  jyt_turn.no_park++;
  JytValue res = jyt_jobs_pal_invoker ? jyt_jobs_pal_invoker(jyt_jobs_pal_step_fn, &op_val, &cur_state, &arg) : jyt_nil();
  jyt_turn.no_park--;
  jyt_region_suspend_end(saved_region);
  jyt_value_release(op_val);
  jyt_value_release(cur_state);
  jyt_value_release(arg);
  if (res.kind == JYT_JSON) {
    JytValue state = jyt_json_get_key_borrowed(&res, "state");
    if (res.as.json_value && jyt_rc_object_is_unique(res.as.json_value)) {
      jyt_json_object_set_take(res.as.json_value, "state", jyt_nil());
    }
    slot->state = jyt_value_copy_isolated(state);
    jyt_value_release(state);
    JytValue notify = jyt_json_get_key_borrowed(&res, "notify");
    int should_notify = notify.kind == JYT_BOOL && notify.as.bool_value;
    jyt_value_release(notify);
    if (should_notify) pthread_cond_broadcast(&slot->cond);
  }
  return res;
}

static JytValue jyt_jobs_pal_take_out_isolated(JytValue res) {
  if (res.kind != JYT_JSON) {
    jyt_value_release(res);
    return jyt_nil();
  }
  JytValue out = jyt_json_get_key_borrowed(&res, "out");
  JytValue isolated = jyt_value_copy_isolated(out);
  jyt_value_release(out);
  jyt_value_release(res);
  return isolated;
}

static JytJobSlot *jyt_named_job_find(unsigned long id) {
  JytJobSlot *found = NULL;
  pthread_mutex_lock(&jyt_named_jobs_mutex);
  for (JytJobSlot *job = jyt_named_jobs; job; job = job->next) {
    if (job->id == id) { found = job; break; }
  }
  pthread_mutex_unlock(&jyt_named_jobs_mutex);
  return found;
}

JYT_RT_INTERNAL void jyt_jobs_mark_system_hidden(JytValue job_desc) {
  if (job_desc.kind != JYT_JSON || !job_desc.as.json_value) return;
  JytValue *jid = jyt_json_find_value_range(job_desc.as.json_value, "id", 2);
  if (!jid || jid->kind != JYT_INT || jid->as.int_value <= 0) return;
  JytJobSlot *job = jyt_named_job_find((unsigned long)jid->as.int_value);
  if (!job) return;
  pthread_mutex_lock(&job->mutex);
  JytValue pool_desc = job->pool;
  JytValue *pid = (pool_desc.kind == JYT_JSON && pool_desc.as.json_value)
    ? jyt_json_find_value_range(pool_desc.as.json_value, "id", 2) : NULL;
  unsigned long pool_id = (pid && pid->kind == JYT_INT && pid->as.int_value > 0) ? (unsigned long)pid->as.int_value : 0;
  pthread_mutex_unlock(&job->mutex);
  JytStatelessWorkerPool *pool = pool_id ? jyt_stateless_worker_pool_find(pool_id) : NULL;
  if (!pool) return;
  pthread_mutex_lock(&pool->mutex);
  pool->system_hidden = 1;
  for (long i = 0; i < pool->max_workers; i++) {
    if (pool->live[i]) jyt_actor_mark_system_hidden(pool->actors[i]);
  }
  pthread_mutex_unlock(&pool->mutex);
}

static unsigned long jyt_named_job_id(JytValue descriptor) {
  if (descriptor.kind != JYT_JSON) {
    jyt_runtime_error("Jobs operation expects a Job descriptor");
    jyt_value_release(descriptor);
    return 0;
  }
  JytValue id = jyt_json_get_key(descriptor, "id");
  if (id.kind != JYT_INT || id.as.int_value <= 0) {
    jyt_runtime_error("invalid Job descriptor");
    jyt_value_release(id);
    return 0;
  }
  unsigned long out = (unsigned long)id.as.int_value;
  jyt_value_release(id);
  return out;
}

static JytValue jyt_named_job_descriptor(JytJobSlot *job) {
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "kind", jyt_string("job"));
  jyt_json_object_set_take(object, "id", jyt_int((long)job->id));
  jyt_json_object_set_take(object, "name", jyt_string(job->name));
  jyt_json_object_set_take(object, "worker", jyt_string(job->worker_name));
  jyt_json_object_set_take(object, "retries", jyt_int(job->max_retries));
  jyt_json_object_set_take(object, "backoff_ms", jyt_int(job->backoff_ms));
  jyt_json_object_set_take(object, "max_backoff_ms", jyt_int(job->max_backoff_ms));
  jyt_json_object_set_take(object, "durable", jyt_bool(job->journal_path && *job->journal_path));
  if (job->journal_path) jyt_json_object_set_take(object, "journal_path", jyt_string(job->journal_path));
  return jyt_json_value_take(object);
}

static long jyt_json_long_field(JytValue object, const char *key, long fallback) {
  JytValue value = jyt_json_get_key_borrowed(&object, key);
  long out = value.kind == JYT_INT ? value.as.int_value : fallback;
  jyt_value_release(value);
  return out;
}

static int jyt_json_bool_field(JytValue object, const char *key) {
  JytValue value = jyt_json_get_key_borrowed(&object, key);
  int out = value.kind == JYT_BOOL && value.as.bool_value;
  jyt_value_release(value);
  return out;
}

static void jyt_named_job_cancel_completion(JytNamedJobCompletion *completion) {
  if (!completion) return;
  jyt_value_release(completion->payload);
  free(completion);
}

static void jyt_named_job_complete(JytValue result, void *context);
static void jyt_named_job_cancel(void *context);

static JytValue jyt_partition_call(JytWorkerContextFn context_fn, void *context,
                                   JytLlvmWorkerFn llvm_fn, JytValue message) {
  if (llvm_fn) {
    JytValue *boxed = jyt_llvm_box_value(message);
    JytValue *result = llvm_fn(boxed);
    jyt_llvm_release_value_ptr(boxed);
    if (!result) return jyt_nil();
    JytValue out = jyt_value_clone(*result);
    jyt_llvm_release_value_ptr(result);
    return out;
  }
  if (context_fn) return context_fn(message, context);
  
  jyt_value_release(message);
  return jyt_nil();
}

static unsigned long long jyt_partition_hash_bytes(const unsigned char *data, size_t len) {
  unsigned long long hash = 1469598103934665603ULL;
  for (size_t i = 0; i < len; i++) {
    hash ^= (unsigned long long)data[i];
    hash *= 1099511628211ULL;
  }
  return hash;
}

static long jyt_named_job_partition_index(JytJobSlot *job, JytValue payload) {
  if (!job || job->partition_count <= 0) return -1;
  JytValue key = jyt_partition_call(job->partition_context_fn,
                                    job->partition_context, job->partition_llvm_fn,
                                    jyt_value_clone(payload));
  JytValue canonical = jyt_json_stringify_canonical(key);
  JytTextView text = jyt_text_view(&canonical);
  unsigned long long hash = jyt_partition_hash_bytes((const unsigned char *)text.data, text.length);
  free(text.owned);
  jyt_value_release(canonical);
  return (long)(hash % (unsigned long long)job->partition_count);
}

static JytValue jyt_partition_worker_call(JytValue message, void *context) {
  JytPartitionWorkerContext *worker = (JytPartitionWorkerContext *)context;
  if (!worker || !worker->job) {
    jyt_value_release(message);
    return jyt_nil();
  }
  JytValue partition_value = jyt_json_get_key_borrowed(&message, "partition");
  JytValue payload = jyt_json_get_key(message, "payload");
  long partition = partition_value.kind == JYT_INT ? partition_value.as.int_value : -1;
  jyt_value_release(partition_value);
  JytJobSlot *job = worker->job;
  if (partition < 0 || partition >= job->partition_count) {
    jyt_value_release(payload);
    return jyt_nil();
  }
  unsigned long long wait_started = 0;
  int waited = pthread_mutex_trylock(&job->partition_mutexes[partition]) != 0;
  if (waited) {
    wait_started = jyt_now_ns();
    pthread_mutex_lock(&job->partition_mutexes[partition]);
  }
  if (waited) {
    unsigned long long waited_ns = jyt_now_ns() - wait_started;
    pthread_mutex_lock(&job->mutex);
    job->partition_waits++;
    if (waited_ns > job->partition_wait_max_ns) job->partition_wait_max_ns = waited_ns;
    pthread_mutex_unlock(&job->mutex);
  }
  jyt_turn.no_park++;
  JytValue result = jyt_partition_call(worker->context_fn, worker->context,
                                       worker->llvm_fn, payload);
  jyt_turn.no_park--;
  pthread_mutex_unlock(&job->partition_mutexes[partition]);
  return result;
}

static void jyt_partition_worker_context_free(void *context) {
  JytPartitionWorkerContext *worker = (JytPartitionWorkerContext *)context;
  if (!worker) return;
  if (worker->context_free && worker->context) worker->context_free(worker->context);
  free(worker);
}

static int jyt_named_job_schedule_attempt(JytNamedJobCompletion *completion) {
  if (!completion || !completion->job) return 0;
  JytValue worker_payload = jyt_value_clone(completion->payload);
  if (completion->job->partition_count > 0) {
    JytJsonObject *wrapped = jyt_json_object_new();
    jyt_json_object_set_take(wrapped, "partition", jyt_int(completion->partition_index));
    jyt_json_object_set_take(wrapped, "payload", worker_payload);
    worker_payload = jyt_json_value_take(wrapped);
  }
  JytValue accepted_value = jyt_workers_enqueue_internal(
    jyt_value_clone(completion->job->pool),
    worker_payload,
    jyt_named_job_complete,
    jyt_named_job_cancel,
    completion
  );
  int accepted = accepted_value.kind == JYT_BOOL && accepted_value.as.bool_value;
  jyt_value_release(accepted_value);
  return accepted;
}

static void jyt_named_job_finish_failure(JytNamedJobCompletion *completion, const char *error) {
  JytJobSlot *job = completion ? completion->job : NULL;
  if (!job) { jyt_named_job_cancel_completion(completion); return; }
  pthread_mutex_lock(&job->mutex);
  if (jyt_jobs_pal_is_registered() && job->state.kind == JYT_JSON) {
    JytJsonObject *arg = jyt_json_object_new();
    jyt_json_object_set_take(arg, "receipt_id", jyt_int((long)completion->receipt_id));
    jyt_json_object_set_take(arg, "attempt", jyt_int(completion->attempt));
    jyt_json_object_set_take(arg, "error", jyt_string(error ? error : "worker_failed"));
    jyt_json_object_set_take(arg, "payload", jyt_value_copy_isolated(completion->payload));
    jyt_value_release(jyt_jobs_pal_step_locked(job, "fail_terminal", jyt_json_value_take(arg)));
  } else {
    for (JytJobFallbackReceipt *rec = job->fallback_head; rec; rec = rec->next) {
      if (rec->id == completion->receipt_id && !rec->done) {
        rec->failed = 1;
        rec->done = 1;
        free(rec->error);
        rec->error = jyt_strdup(error ? error : "worker_failed");
        pthread_cond_broadcast(&job->cond);
        break;
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  jyt_named_job_cancel_completion(completion);
}

static void jyt_named_job_retry_timespec(unsigned long long delay_ns, struct timespec *deadline) {
  clock_gettime(CLOCK_REALTIME, deadline);
  deadline->tv_sec += (time_t)(delay_ns / 1000000000ULL);
  deadline->tv_nsec += (long)(delay_ns % 1000000000ULL);
  if (deadline->tv_nsec >= 1000000000L) {
    deadline->tv_sec += deadline->tv_nsec / 1000000000L;
    deadline->tv_nsec %= 1000000000L;
  }
}

static void *jyt_named_job_retry_main(void *unused) {
  (void)unused;
  pthread_mutex_lock(&jyt_named_job_retry_mutex);
  while (!jyt_named_job_retry_stopping) {
    while (!jyt_named_job_retry_stopping && !jyt_named_job_retries) {
      pthread_cond_wait(&jyt_named_job_retry_cond, &jyt_named_job_retry_mutex);
    }
    if (jyt_named_job_retry_stopping) break;
    unsigned long long now = jyt_jobs_now_ns();
    JytNamedJobRetry *node = jyt_named_job_retries;
    if (node && node->due_ns > now) {
      if (jyt_jobs_test_clock_active()) {
        pthread_cond_wait(&jyt_named_job_retry_cond, &jyt_named_job_retry_mutex);
      } else {
        struct timespec deadline;
        jyt_named_job_retry_timespec(node->due_ns - now, &deadline);
        pthread_cond_timedwait(&jyt_named_job_retry_cond, &jyt_named_job_retry_mutex, &deadline);
      }
      continue;
    }
    if (!node) continue;
    jyt_named_job_retries = node->next;
    pthread_mutex_unlock(&jyt_named_job_retry_mutex);
    if (!jyt_named_job_schedule_attempt(node->completion)) {
      jyt_named_job_finish_failure(node->completion, "retry_queue_full");
    }
    free(node);
    pthread_mutex_lock(&jyt_named_job_retry_mutex);
  }
  JytNamedJobRetry *pending = jyt_named_job_retries;
  jyt_named_job_retries = NULL;
  pthread_mutex_unlock(&jyt_named_job_retry_mutex);
  while (pending) {
    JytNamedJobRetry *next = pending->next;
    jyt_named_job_finish_failure(pending->completion, "runtime_shutdown");
    free(pending);
    pending = next;
  }
  return NULL;
}

static int jyt_named_job_schedule_retry(JytNamedJobCompletion *completion, long delay_ms) {
  if (!completion || !completion->job) return 0;
  if (delay_ms <= 0) return jyt_named_job_schedule_attempt(completion);
  JytNamedJobRetry *node = (JytNamedJobRetry *)jyt_xmalloc(sizeof(JytNamedJobRetry));
  node->completion = completion;
  node->due_ns = jyt_jobs_now_ns() + (unsigned long long)delay_ms * 1000000ULL;
  node->next = NULL;
  pthread_mutex_lock(&jyt_named_job_retry_mutex);
  if (jyt_named_job_retry_stopping) {
    pthread_mutex_unlock(&jyt_named_job_retry_mutex);
    free(node);
    return 0;
  }
  if (!jyt_named_job_retry_started) {
    jyt_named_job_retry_started = 1;
    if (pthread_create(&jyt_named_job_retry_thread, NULL, jyt_named_job_retry_main, NULL) != 0) {
      jyt_named_job_retry_started = 0;
      pthread_mutex_unlock(&jyt_named_job_retry_mutex);
      free(node);
      return 0;
    }
  }
  JytNamedJobRetry **slot = &jyt_named_job_retries;
  while (*slot && (*slot)->due_ns <= node->due_ns) slot = &(*slot)->next;
  node->next = *slot;
  *slot = node;
  pthread_cond_broadcast(&jyt_named_job_retry_cond);
  pthread_mutex_unlock(&jyt_named_job_retry_mutex);
  return 1;
}

static void jyt_named_job_complete(JytValue result, void *context) {
  JytNamedJobCompletion *completion = (JytNamedJobCompletion *)context;
  if (!completion || !completion->job) {
    jyt_value_release(result);
    jyt_named_job_cancel_completion(completion);
    return;
  }
  JytJobSlot *job = completion->job;
  pthread_mutex_lock(&job->mutex);
  if (jyt_jobs_pal_is_registered() && job->state.kind == JYT_JSON) {
    JytJsonObject *arg = jyt_json_object_new();
    JytValue isolated_result = jyt_value_copy_isolated(result);
    jyt_value_release(result);
    jyt_json_object_set_take(arg, "receipt_id", jyt_int((long)completion->receipt_id));
    jyt_json_object_set_take(arg, "attempt", jyt_int(completion->attempt));
    jyt_json_object_set_take(arg, "result", isolated_result);
    jyt_json_object_set_take(arg, "payload", jyt_value_copy_isolated(completion->payload));
    jyt_json_object_set_take(arg, "stopped", jyt_bool(__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0));
    JytValue step = jyt_jobs_pal_step_locked(job, "complete", jyt_json_value_take(arg));
    JytValue action_val = step.kind == JYT_JSON ? jyt_json_get_key_borrowed(&step, "action") : jyt_nil();
    int is_retry = action_val.kind == JYT_STRING && jyt_string_value_compare_cstr(&action_val, "retry") == 0;
    jyt_value_release(action_val);
    long delay_ms = is_retry ? jyt_json_long_field(step, "delay_ms", 0) : 0;
    long next_attempt = is_retry ? jyt_json_long_field(step, "next_attempt", completion->attempt + 1) : 0;
    jyt_value_release(step);
    pthread_mutex_unlock(&job->mutex);
    if (is_retry) {
      completion->attempt = next_attempt;
      if (jyt_named_job_schedule_retry(completion, delay_ms)) return;
      jyt_named_job_finish_failure(completion, "retry_queue_full");
      return;
    }
    jyt_named_job_cancel_completion(completion);
    return;
  }
  /* Minimal fallback for standalone C harnesses that do not link stdlib/Jobs.hey. */
  int is_err = jyt_object_kind_is(result, "result");
  int failed = 0;
  JytValue ok_value = result;
  char *err_str = NULL;
  if (is_err) {
    JytValue ok_field = jyt_json_get_key_borrowed(&result, "ok");
    int ok_bool = ok_field.kind == JYT_BOOL && ok_field.as.bool_value;
    jyt_value_release(ok_field);
    if (ok_bool) {
      ok_value = jyt_json_get_key_borrowed(&result, "value");
    } else {
      failed = 1;
      ok_value = jyt_nil();
      JytValue msg = jyt_json_get_key_borrowed(&result, "error");
      err_str = msg.kind == JYT_STRING ? jyt_value_to_owned_cstr(msg) : jyt_strdup("worker_failed");
      jyt_value_release(msg);
    }
    jyt_value_release(result);
  }
  for (JytJobFallbackReceipt *rec = job->fallback_head; rec; rec = rec->next) {
    if (rec->id == completion->receipt_id && !rec->done) {
      rec->done = 1;
      rec->failed = failed;
      if (failed) rec->error = err_str;
      else rec->value = jyt_value_copy_isolated(ok_value);
      err_str = NULL;
      pthread_cond_broadcast(&job->cond);
      break;
    }
  }
  pthread_mutex_unlock(&job->mutex);
  free(err_str);
  jyt_value_release(ok_value);
  jyt_named_job_cancel_completion(completion);
}

static void jyt_named_job_cancel(void *context) {
  JytNamedJobCompletion *completion = (JytNamedJobCompletion *)context;
  if (!completion || !completion->job) { jyt_named_job_cancel_completion(completion); return; }
  JytJobSlot *job = completion->job;
  pthread_mutex_lock(&job->mutex);
  if (jyt_jobs_pal_is_registered() && job->state.kind == JYT_JSON) {
    jyt_value_release(jyt_jobs_pal_step_locked(job, "cancel_task", jyt_int((long)completion->receipt_id)));
  } else {
    for (JytJobFallbackReceipt *rec = job->fallback_head; rec; rec = rec->next) {
      if (rec->id == completion->receipt_id && !rec->done) {
        rec->done = 1;
        rec->failed = 1;
        rec->error = jyt_strdup("cancelled");
        pthread_cond_broadcast(&job->cond);
        break;
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  jyt_named_job_cancel_completion(completion);
}

static void jyt_named_job_cancel_pending_retries(JytJobSlot *job) {
  JytNamedJobRetry *removed = NULL;
  pthread_mutex_lock(&jyt_named_job_retry_mutex);
  JytNamedJobRetry **slot = &jyt_named_job_retries;
  while (*slot) {
    JytNamedJobRetry *node = *slot;
    if (node->completion && node->completion->job == job) {
      *slot = node->next;
      node->next = removed;
      removed = node;
    } else {
      slot = &node->next;
    }
  }
  pthread_cond_broadcast(&jyt_named_job_retry_cond);
  pthread_mutex_unlock(&jyt_named_job_retry_mutex);
  while (removed) {
    JytNamedJobRetry *next = removed->next;
    jyt_named_job_cancel(removed->completion);
    free(removed);
    removed = next;
  }
}

JYT_RT_INTERNAL void jyt_named_job_retry_shutdown(void) {
  pthread_mutex_lock(&jyt_named_job_retry_mutex);
  if (!jyt_named_job_retry_started) {
    jyt_named_job_retry_stopping = 1;
    pthread_mutex_unlock(&jyt_named_job_retry_mutex);
    return;
  }
  jyt_named_job_retry_stopping = 1;
  pthread_cond_broadcast(&jyt_named_job_retry_cond);
  pthread_mutex_unlock(&jyt_named_job_retry_mutex);
  pthread_join(jyt_named_job_retry_thread, NULL);
  jyt_named_job_retry_started = 0;
}

static const char *jyt_named_job_ensure_mismatch_option(const JytJobSlot *other,
                                                        long eff_count, long eff_min_workers, long eff_max_workers,
                                                        long eff_latency_target_ns, long eff_capacity,
                                                        long eff_retries, long eff_result_capacity,
                                                        long eff_dead_letter_capacity, long eff_backoff_ms,
                                                        long eff_max_backoff_ms, long eff_idempotency_capacity,
                                                        const char *eff_journal_path, long eff_journal_compact_after,
                                                        const char *eff_partition_name,
                                                        JytLlvmWorkerFn partition_llvm_fn, long eff_partition_count,
                                                        long eff_attempt_timeout_ns,
                                                        long eff_scale_interval_ms, long eff_scale_down_idle_ms) {
  if (other->cfg_count != eff_count) return "count";
  if (other->cfg_min_workers != eff_min_workers) return "min_workers";
  if (other->cfg_max_workers != eff_max_workers) return "max_workers";
  if (other->cfg_latency_target_ns != eff_latency_target_ns) return "latency_target_ns";
  if (other->cfg_capacity != eff_capacity) return "capacity";
  if (other->cfg_scale_interval_ms != eff_scale_interval_ms) return "scale_interval_ms";
  if (other->cfg_scale_down_idle_ms != eff_scale_down_idle_ms) return "scale_down_idle_ms";
  if (other->max_retries != eff_retries) return "retries";
  if (other->result_capacity != eff_result_capacity) return "result_capacity";
  if (other->dead_letter_capacity != eff_dead_letter_capacity) return "dead_letter_capacity";
  if (other->backoff_ms != eff_backoff_ms) return "backoff_ms";
  if (other->max_backoff_ms != eff_max_backoff_ms) return "max_backoff_ms";
  if (other->idempotency_capacity != eff_idempotency_capacity) return "idempotency_capacity";
  if (((other->journal_path == NULL) != (eff_journal_path == NULL)) ||
      (eff_journal_path && strcmp(other->journal_path, eff_journal_path) != 0)) {
    return "journal_path";
  }
  if (other->journal_compact_after != eff_journal_compact_after) return "journal_compact_after";
  if (other->partition_count != eff_partition_count) return "partitions";
  if (eff_partition_count > 0) {
    const char *running_pname = other->partition_name ? other->partition_name : "";
    const char *wanted_pname = eff_partition_name ? eff_partition_name : "";
    if (partition_llvm_fn != other->partition_llvm_fn ||
        strcmp(running_pname, wanted_pname) != 0) {
      return "partition_by";
    }
  }
  if (other->attempt_timeout_ns != eff_attempt_timeout_ns) return "attempt_timeout_ns";
  return NULL;
}

static void jyt_jobs_pal_init_slot(JytJobSlot *job) {
  if (!jyt_jobs_pal_is_registered()) return;
  JytJsonObject *cfg = jyt_json_object_new();
  jyt_json_object_set_take(cfg, "name", jyt_string(job->name));
  jyt_json_object_set_take(cfg, "worker", jyt_string(job->worker_name));
  jyt_json_object_set_take(cfg, "retries", jyt_int(job->max_retries));
  jyt_json_object_set_take(cfg, "result_capacity", jyt_int(job->result_capacity));
  jyt_json_object_set_take(cfg, "attempt_timeout_ns", jyt_int(job->attempt_timeout_ns));
  jyt_json_object_set_take(cfg, "dead_letter_capacity", jyt_int(job->dead_letter_capacity));
  jyt_json_object_set_take(cfg, "backoff_ms", jyt_int(job->backoff_ms));
  jyt_json_object_set_take(cfg, "max_backoff_ms", jyt_int(job->max_backoff_ms));
  jyt_json_object_set_take(cfg, "idempotency_capacity", jyt_int(job->idempotency_capacity));
  jyt_json_object_set_take(cfg, "journal_path", jyt_string(job->journal_path ? job->journal_path : ""));
  jyt_json_object_set_take(cfg, "journal_compact_after", jyt_int(job->journal_compact_after));
  jyt_json_object_set_take(cfg, "partition_count", jyt_int(job->partition_count));
  jyt_json_object_set_take(cfg, "partition_by", jyt_string(job->partition_name ? job->partition_name : ""));
  jyt_json_object_set_take(cfg, "scale_interval_ms", jyt_int(job->cfg_scale_interval_ms));
  jyt_json_object_set_take(cfg, "scale_down_idle_ms", jyt_int(job->cfg_scale_down_idle_ms));
  pthread_mutex_lock(&job->mutex);
  if (job->state.kind == JYT_JSON) {
    pthread_mutex_unlock(&job->mutex);
    jyt_value_release(jyt_json_value_take(cfg));
    return;
  }
  JytValue init_res = jyt_jobs_pal_step_locked(job, "init", jyt_json_value_take(cfg));
  JytValue replay_items = init_res.kind == JYT_JSON ? jyt_json_get_key_borrowed(&init_res, "replay_items") : jyt_nil();
  JytValue isolated_replay = jyt_value_copy_isolated(replay_items);
  jyt_value_release(replay_items);
  jyt_value_release(init_res);
  pthread_mutex_unlock(&job->mutex);
  if (isolated_replay.kind == JYT_ARRAY && isolated_replay.as.array_value) {
    JytJsonArray *arr = isolated_replay.as.array_value;
    for (size_t i = 0; i < arr->count; i++) {
      int item_rel = 0;
      JytValue item = jyt_json_array_borrow_elem(arr, i, &item_rel);
      long rid = jyt_json_long_field(item, "receipt_id", 0);
      long att = jyt_json_long_field(item, "attempt", 1);
      JytValue payload = jyt_json_get_key_borrowed(&item, "payload");
      if (item_rel) jyt_value_release(item);
      long p_idx = jyt_named_job_partition_index(job, payload);
      JytNamedJobCompletion *completion = (JytNamedJobCompletion *)jyt_xmalloc(sizeof(JytNamedJobCompletion));
      completion->job = job;
      completion->receipt_id = (unsigned long)rid;
      completion->attempt = att > 0 ? att : 1;
      completion->partition_index = p_idx;
      completion->payload = jyt_value_copy_isolated(payload);
      jyt_value_release(payload);
      int accepted = jyt_named_job_schedule_attempt(completion);
      if (!accepted) jyt_named_job_cancel_completion(completion);
      pthread_mutex_lock(&job->mutex);
      JytJsonObject *upd = jyt_json_object_new();
      jyt_json_object_set_take(upd, "receipt_id", jyt_int(rid));
      jyt_json_object_set_take(upd, "partition", jyt_int(p_idx));
      jyt_json_object_set_take(upd, "accepted", jyt_bool(accepted));
      jyt_value_release(jyt_jobs_pal_step_locked(job, "replay_update", jyt_json_value_take(upd)));
      pthread_mutex_unlock(&job->mutex);
    }
  }
  jyt_value_release(isolated_replay);
}

static JytValue jyt_jobs_define_or_ensure_worker_common(const char *name, const char *worker_name,
                                                        JytWorkerContextFn context_fn,
                                                        void *context, JytWorkerContextFreeFn context_free,
                                                        JytLlvmWorkerFn llvm_fn, long count, long min_workers, long max_workers,
                                                        long latency_target_ns, long capacity,
                                                        long retries, long result_capacity, long dead_letter_capacity,
                                                        long backoff_ms, long max_backoff_ms,
                                                        long idempotency_capacity,
                                                        const char *journal_path, long journal_compact_after,
                                                        const char *partition_name,
                                                        JytWorkerContextFn partition_context_fn, void *partition_context,
                                                        JytWorkerContextFreeFn partition_context_free,
                                                        JytLlvmWorkerFn partition_llvm_fn, long partition_count,
                                                        long attempt_timeout_ns, long decision_log_capacity,
                                                        long scale_interval_ms, long scale_down_idle_ms,
                                                        int ensure_if_running) {
  const char *ctor_name = ensure_if_running ? "Jobs.ensure" : "Jobs.define";
  if (count > 0 && (min_workers > 0 || max_workers > 0 || latency_target_ns > 0 || scale_interval_ms > 0 || scale_down_idle_ms > 0)) {
    char message[256];
    snprintf(message, sizeof(message), "%s count is a fixed size and cannot be combined with min_workers, max_workers, latency_target_ns, scale_interval_ms or scale_down_idle_ms", ctor_name);
    if (context_free && context) context_free(context);
    if (partition_context_free && partition_context) partition_context_free(partition_context);
    jyt_runtime_error(message);
    return jyt_nil();
  }
  if (min_workers > 0 && max_workers > 0 && max_workers < min_workers) {
    char message[256];
    snprintf(message, sizeof(message), "%s max_workers must be at least min_workers, got %ld and %ld", ctor_name, max_workers, min_workers);
    if (context_free && context) context_free(context);
    if (partition_context_free && partition_context) partition_context_free(partition_context);
    jyt_runtime_error(message);
    return jyt_nil();
  }
  int has_partition_fn = partition_context_fn || partition_llvm_fn;
  if ((has_partition_fn && partition_count <= 0) || (!has_partition_fn && partition_count > 0)) {
    char message[256];
    snprintf(message, sizeof(message), "%s partitioning requires both partition_by and partitions", ctor_name);
    if (context_free && context) context_free(context);
    if (partition_context_free && partition_context) partition_context_free(partition_context);
    jyt_runtime_error(message);
    return jyt_nil();
  }
  const char *wanted = name && *name ? name : (worker_name && *worker_name ? worker_name : "Job");
  const char *eff_worker_name = worker_name && *worker_name ? worker_name : "worker";
  long eff_count = count > 0 ? count : 0;
  long eff_min_workers = min_workers > 0 ? min_workers : 0;
  long eff_max_workers = max_workers > 0 ? max_workers : 0;
  long eff_latency_target_ns = latency_target_ns > 0 ? latency_target_ns : 0;
  long eff_capacity = capacity > 0 ? capacity : 0;
  long eff_retries = retries >= 0 ? retries : 0;
  long eff_result_capacity = result_capacity > 0 ? result_capacity : 1024;
  long eff_dead_letter_capacity = dead_letter_capacity > 0 ? dead_letter_capacity : 128;
  long eff_backoff_ms = backoff_ms >= 0 ? backoff_ms : 0;
  long eff_max_backoff_ms = max_backoff_ms >= eff_backoff_ms ? max_backoff_ms : eff_backoff_ms;
  long eff_idempotency_capacity = idempotency_capacity > 0 ? idempotency_capacity : 1024;
  const char *eff_journal_path = journal_path && *journal_path ? journal_path : NULL;
  long eff_journal_compact_after = journal_compact_after > 0 ? journal_compact_after : 4096;
  long eff_partition_count = partition_count > 0 ? partition_count : 0;
  const char *eff_partition_name = eff_partition_count > 0 && partition_name ? partition_name : NULL;
  long eff_attempt_timeout_ns = attempt_timeout_ns > 0 ? attempt_timeout_ns : 0;
  long eff_scale_interval_ms = scale_interval_ms > 0 ? scale_interval_ms : 0;
  long eff_scale_down_idle_ms = scale_down_idle_ms > 0 ? scale_down_idle_ms : 0;

  pthread_mutex_lock(&jyt_named_jobs_mutex);
  for (;;) {
    int waiting = 0;
    for (JytJobSlot *other = jyt_named_jobs; other; other = other->next) {
      if (!__atomic_load_n(&other->stopped, __ATOMIC_ACQUIRE) && strcmp(other->name, wanted) == 0) {
        if (other->creating) {
          waiting = 1;
          pthread_cond_wait(&jyt_named_jobs_cond, &jyt_named_jobs_mutex);
          break;
        }
        if (!ensure_if_running) {
          char message[512];
          snprintf(message, sizeof(message), "Jobs.define name '%s' is already defined by a running Job; stop it first or choose another name", wanted);
          if (context_free && context) context_free(context);
          if (partition_context_free && partition_context) partition_context_free(partition_context);
          pthread_mutex_unlock(&jyt_named_jobs_mutex);
          jyt_runtime_error(message);
          return jyt_nil();
        }
        int same_worker = strcmp(other->worker_name, eff_worker_name) == 0 &&
                          other->worker_llvm_fn == llvm_fn;
        if (!same_worker) {
          char message[512];
          snprintf(message, sizeof(message), "Jobs.ensure name '%s' is already running with worker '%s' (requested '%s')",
                   wanted, other->worker_name, eff_worker_name);
          if (context_free && context) context_free(context);
          if (partition_context_free && partition_context) partition_context_free(partition_context);
          pthread_mutex_unlock(&jyt_named_jobs_mutex);
          jyt_runtime_error(message);
          return jyt_nil();
        }
        const char *mismatch_opt = jyt_named_job_ensure_mismatch_option(
            other, eff_count, eff_min_workers, eff_max_workers, eff_latency_target_ns, eff_capacity,
            eff_retries, eff_result_capacity, eff_dead_letter_capacity, eff_backoff_ms, eff_max_backoff_ms,
            eff_idempotency_capacity, eff_journal_path, eff_journal_compact_after,
            eff_partition_name, partition_llvm_fn, eff_partition_count, eff_attempt_timeout_ns,
            eff_scale_interval_ms, eff_scale_down_idle_ms);
        if (mismatch_opt) {
          char message[512];
          snprintf(message, sizeof(message), "Jobs.ensure name '%s' is already running with incompatible %s",
                   wanted, mismatch_opt);
          if (context_free && context) context_free(context);
          if (partition_context_free && partition_context) partition_context_free(partition_context);
          pthread_mutex_unlock(&jyt_named_jobs_mutex);
          jyt_runtime_error(message);
          return jyt_nil();
        }
        JytValue existing_desc = jyt_named_job_descriptor(other);
        if (context_free && context) context_free(context);
        if (partition_context_free && partition_context) partition_context_free(partition_context);
        pthread_mutex_unlock(&jyt_named_jobs_mutex);
        return existing_desc;
      }
    }
    if (!waiting) break;
  }

  JytJobSlot *job = (JytJobSlot *)jyt_xmalloc(sizeof(JytJobSlot));
  memset(job, 0, sizeof(*job));
  job->name = jyt_strdup(wanted);
  job->worker_name = jyt_strdup(eff_worker_name);
  job->worker_llvm_fn = llvm_fn;
  job->cfg_count = eff_count;
  job->cfg_min_workers = eff_min_workers;
  job->cfg_max_workers = eff_max_workers;
  job->cfg_latency_target_ns = eff_latency_target_ns;
  job->cfg_capacity = eff_capacity;
  job->cfg_scale_interval_ms = eff_scale_interval_ms;
  job->cfg_scale_down_idle_ms = eff_scale_down_idle_ms;
  job->creating = 1;
  pthread_mutex_init(&job->mutex, NULL);
  pthread_cond_init(&job->cond, NULL);
  job->state = jyt_nil();
  job->fallback_next_id = 1;
  job->max_retries = eff_retries;
  job->result_capacity = eff_result_capacity;
  job->dead_letter_capacity = eff_dead_letter_capacity;
  job->backoff_ms = eff_backoff_ms;
  job->max_backoff_ms = eff_max_backoff_ms;
  job->idempotency_capacity = eff_idempotency_capacity;
  job->journal_path = eff_journal_path ? jyt_strdup(eff_journal_path) : NULL;
  job->journal_compact_after = eff_journal_compact_after;
  job->partition_count = eff_partition_count;
  job->partition_name = eff_partition_name ? jyt_strdup(eff_partition_name) : NULL;
  job->partition_context_fn = partition_context_fn;
  job->partition_context = partition_context;
  job->partition_context_free = partition_context_free;
  job->partition_llvm_fn = partition_llvm_fn;
  job->attempt_timeout_ns = eff_attempt_timeout_ns;
  job->id = jyt_next_named_job_id++;
  job->next = jyt_named_jobs;
  jyt_named_jobs = job;
  pthread_mutex_unlock(&jyt_named_jobs_mutex);

  if (job->partition_count > 0) {
    job->partition_mutexes = (pthread_mutex_t *)jyt_xmalloc(sizeof(pthread_mutex_t) * (size_t)job->partition_count);
    job->partition_enqueued = (unsigned long long *)calloc((size_t)job->partition_count, sizeof(unsigned long long));
    if (!job->partition_enqueued) abort();
    for (long i = 0; i < job->partition_count; i++) pthread_mutex_init(&job->partition_mutexes[i], NULL);
    JytPartitionWorkerContext *worker = (JytPartitionWorkerContext *)jyt_xmalloc(sizeof(JytPartitionWorkerContext));
    worker->job = job;
    worker->context_fn = context_fn;
    worker->context = context;
    worker->context_free = context_free;
    worker->llvm_fn = llvm_fn;
    job->pool = jyt_workers_create_common(job->worker_name, jyt_partition_worker_call, worker,
                                           jyt_partition_worker_context_free, NULL, count, min_workers, max_workers,
                                           latency_target_ns, capacity, JYT_COST_JOB_ITEM,
                                           eff_scale_interval_ms, eff_scale_down_idle_ms);
  } else {
    job->pool = jyt_workers_create_common(job->worker_name, context_fn, context, context_free, llvm_fn,
                                           count, min_workers, max_workers, latency_target_ns, capacity, JYT_COST_JOB_ITEM,
                                           eff_scale_interval_ms, eff_scale_down_idle_ms);
  }
  if (attempt_timeout_ns > 0 && job->pool.kind == JYT_JSON) {
    JytStatelessWorkerPool *attempt_pool = jyt_stateless_worker_pool_find(jyt_stateless_worker_pool_id(jyt_value_clone(job->pool)));
    if (attempt_pool) attempt_pool->attempt_timeout_ns = (unsigned long long)attempt_timeout_ns;
  }
  if (decision_log_capacity > 0 && job->pool.kind == JYT_JSON) {
    jyt_stateless_worker_decision_log_enable(jyt_stateless_worker_pool_find(jyt_stateless_worker_pool_id(jyt_value_clone(job->pool))), decision_log_capacity);
  }

  jyt_jobs_pal_init_slot(job);

  pthread_mutex_lock(&jyt_named_jobs_mutex);
  job->creating = 0;
  pthread_cond_broadcast(&jyt_named_jobs_cond);
  pthread_mutex_unlock(&jyt_named_jobs_mutex);
  return jyt_named_job_descriptor(job);
}

static JytValue jyt_jobs_define_worker_common(const char *name, const char *worker_name,
                                               JytWorkerContextFn context_fn,
                                               void *context, JytWorkerContextFreeFn context_free,
                                               JytLlvmWorkerFn llvm_fn, long count, long min_workers, long max_workers,
                                               long latency_target_ns, long capacity,
                                               long retries, long result_capacity, long dead_letter_capacity,
                                               long backoff_ms, long max_backoff_ms,
                                               long idempotency_capacity,
                                               const char *journal_path, long journal_compact_after,
                                               const char *partition_name,
                                               JytWorkerContextFn partition_context_fn, void *partition_context,
                                               JytWorkerContextFreeFn partition_context_free,
                                               JytLlvmWorkerFn partition_llvm_fn, long partition_count,
                                               long attempt_timeout_ns, long decision_log_capacity,
                                               long scale_interval_ms, long scale_down_idle_ms) {
  return jyt_jobs_define_or_ensure_worker_common(
      name, worker_name, context_fn, context, context_free, llvm_fn, count, min_workers, max_workers,
      latency_target_ns, capacity, retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms,
      idempotency_capacity, journal_path, journal_compact_after, partition_name,
      partition_context_fn, partition_context, partition_context_free, partition_llvm_fn, partition_count,
      attempt_timeout_ns, decision_log_capacity, scale_interval_ms, scale_down_idle_ms, 0);
}

JytValue jyt_jobs_pal_lookup_borrowed(JytValue name_value) {
  if (name_value.kind != JYT_STRING || !jyt_string_value_length(&name_value)) {
    jyt_runtime_error("Jobs.lookup name must be a non-empty string");
    return jyt_nil();
  }
  JytCstrLease lease;
  const char *wanted = jyt_cstr_lease_open(&lease, &name_value, "Job name");
  if (!wanted) return jyt_nil();
  JytValue found = jyt_nil();
  pthread_mutex_lock(&jyt_named_jobs_mutex);
  for (;;) {
    int waiting = 0;
    for (JytJobSlot *job = jyt_named_jobs; job; job = job->next) {
      if (!__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) && strcmp(job->name, wanted) == 0) {
        if (job->creating) {
          waiting = 1;
          pthread_cond_wait(&jyt_named_jobs_cond, &jyt_named_jobs_mutex);
          break;
        }
        found = jyt_named_job_descriptor(job);
        break;
      }
    }
    if (!waiting) break;
  }
  pthread_mutex_unlock(&jyt_named_jobs_mutex);
  jyt_cstr_lease_close(&lease);
  return found;
}

JytValue *jyt_llvm_jobs_pal_lookup_value(JytValue *name) {
  return jyt_llvm_box_value(jyt_jobs_pal_lookup_borrowed(name ? *name : jyt_nil()));
}

JytValue *jyt_llvm_jobs_define_worker_value(const char *name, const char *worker_name, JytLlvmWorkerFn fn,
                                            long count, long min_workers, long max_workers,
                                            long latency_target_ns, long capacity, long retries,
                                            long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms,
                                            long idempotency_capacity,
                                            JytValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns) {
  JytCstrLease lease;
  const char *journal_path = NULL;
  if (journal_path_value && journal_path_value->kind != JYT_NIL) {
    if (journal_path_value->kind != JYT_STRING || !jyt_string_value_length(journal_path_value)) {
      jyt_runtime_error("jobs.define journal_path must be a non-empty string");
      return jyt_llvm_box_value(jyt_nil());
    }
    journal_path = jyt_cstr_lease_open(&lease, journal_path_value, "Jobs journal path");
    if (!journal_path) return jyt_llvm_box_value(jyt_nil());
  }
  JytValue result = jyt_jobs_define_worker_common(name, worker_name, NULL, NULL, NULL, fn,
                                                   count, min_workers, max_workers, latency_target_ns,
                                                   capacity, retries, result_capacity, dead_letter_capacity,
                                                   backoff_ms, max_backoff_ms,
                                                   idempotency_capacity,
                                                   journal_path, journal_compact_after,
                                                   partition_name, NULL, NULL, NULL, partition_fn,
                                                   partition_count, attempt_timeout_ns, 0, 0, 0);
  if (journal_path) jyt_cstr_lease_close(&lease);
  return jyt_llvm_box_value(result);
}

JYT_RT_INTERNAL JytValue *jyt_rt_jobs_ensure_worker_value(const char *name, const char *worker_name, JytLlvmWorkerFn fn,
                                            long count, long min_workers, long max_workers,
                                            long latency_target_ns, long capacity, long retries,
                                            long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms,
                                            long idempotency_capacity,
                                            JytValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns) {
  JytCstrLease lease;
  const char *journal_path = NULL;
  if (journal_path_value && journal_path_value->kind != JYT_NIL) {
    if (journal_path_value->kind != JYT_STRING || !jyt_string_value_length(journal_path_value)) {
      jyt_runtime_error("Jobs.ensure journal_path must be a non-empty string");
      return jyt_llvm_box_value(jyt_nil());
    }
    journal_path = jyt_cstr_lease_open(&lease, journal_path_value, "Jobs journal path");
    if (!journal_path) return jyt_llvm_box_value(jyt_nil());
  }
  JytValue result = jyt_jobs_define_or_ensure_worker_common(
      name, worker_name, NULL, NULL, NULL, fn,
      count, min_workers, max_workers, latency_target_ns,
      capacity, retries, result_capacity, dead_letter_capacity,
      backoff_ms, max_backoff_ms,
      idempotency_capacity,
      journal_path, journal_compact_after,
      partition_name, NULL, NULL, NULL, partition_fn,
      partition_count, attempt_timeout_ns, 0, 0, 0, 1);
  if (journal_path) jyt_cstr_lease_close(&lease);
  return jyt_llvm_box_value(result);
}

long jyt_pool_option_check(const char *constructor, const char *option, long value, long minimum) {
  if (value < minimum) {
    char message[256];
    snprintf(message, sizeof(message), "%s option %s must be at least %ld, got %ld",
             constructor ? constructor : "pool", option ? option : "?", minimum, value);
    jyt_runtime_error(message);
    return minimum;
  }
  return value;
}

JYT_RT_INTERNAL long jyt_rt_constructor_int_option(JytValue *value, long minimum, const char *constructor, const char *option) {
  if (value && (value->kind == JYT_BIGINT ||
      (value->kind == JYT_INT && (value->as.int_value < LONG_MIN || value->as.int_value > LONG_MAX)))) {
    jyt_runtime_error("worker constructor option exceeds native integer range");
    return minimum;
  }

  if (!value || value->kind != JYT_INT) {
    char message[256];
    snprintf(message, sizeof(message), "%s option %s must be an Int", constructor ? constructor : "pool", option ? option : "?");
    jyt_runtime_error(message);
    return minimum;
  }
  return jyt_pool_option_check(constructor, option, value->as.int_value, minimum);
}

JytValue *jyt_llvm_worker_name_check(JytValue *value) {
  if (!value || value->kind != JYT_STRING || !jyt_string_value_length(value)) {
    jyt_runtime_error("Jobs.define name must be a non-empty string");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (!jyt_cstr_range_require(jyt_string_value_data(value), jyt_string_value_length(value), "Job name"))
    return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_value_clone(*value));
}

int64_t jyt_llvm_worker_integer_option(JytValue *value, int64_t minimum,
                                     const char *constructor, const char *option) {
  if (minimum < LONG_MIN || minimum > LONG_MAX) {
    jyt_runtime_error("worker constructor minimum exceeds native integer range");
    return 0;
  }
  return (int64_t)jyt_rt_constructor_int_option(value, (long)minimum, constructor, option);
}

static long jyt_worker_long_argument(int64_t value) {
  if (value < LONG_MIN || value > LONG_MAX) {
    jyt_runtime_error("worker constructor argument exceeds native integer range");
    return 0;
  }
  return (long)value;
}

JytValue *jyt_llvm_workers_create_v3(const char *name, JytLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                     int64_t scale_interval_ms, int64_t scale_down_idle_ms,
                                     int64_t min_workers, int64_t max_workers, int64_t latency_target_ns) {
  long c = jyt_worker_long_argument(count);
  long cap = jyt_worker_long_argument(capacity);
  long si = jyt_worker_long_argument(scale_interval_ms);
  long sdi = jyt_worker_long_argument(scale_down_idle_ms);
  long min_w = jyt_worker_long_argument(min_workers);
  long max_w = jyt_worker_long_argument(max_workers);
  long lat_ns = jyt_worker_long_argument(latency_target_ns);
  if (!jyt_pool_size_check("workers", c, min_w, max_w, lat_ns, si, sdi)) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_workers_create_common(name, NULL, NULL, NULL, fn, c, min_w, max_w, lat_ns, cap, JYT_COST_POOL_ITEM, si, sdi));
}

JytValue *jyt_llvm_workers_create_scaled64(const char *name, JytLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                           int64_t scale_interval_ms, int64_t scale_down_idle_ms) {
  return jyt_llvm_workers_create_v3(name, fn, count, capacity, scale_interval_ms, scale_down_idle_ms, 0, 0, 0);
}

JytValue *jyt_llvm_workers_create_fixed64(const char *name, JytLlvmWorkerFn fn, int64_t count, int64_t capacity) {
  return jyt_llvm_workers_create_scaled64(name, fn, count, capacity, 0, 0);
}

static JytValue *jyt_llvm_jobs_define_or_ensure_boxed_name_common(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                                                  int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                                                  int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                                                  int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                                                  JytValue *journal_path_value, int64_t journal_compact_after,
                                                                  const char *partition_name, JytLlvmWorkerFn partition_fn,
                                                                  int64_t partition_count, int64_t attempt_timeout_ns,
                                                                  int64_t scale_interval_ms, int64_t scale_down_idle_ms,
                                                                  int ensure_if_running) {
  JytCstrLease name_lease;
  const char *name = jyt_cstr_lease_open(&name_lease, name_value, "Job name");
  if (!name) return jyt_llvm_box_value(jyt_nil());
  JytCstrLease journal_lease;
  const char *journal_path = NULL;
  if (journal_path_value && journal_path_value->kind != JYT_NIL) {
    if (journal_path_value->kind != JYT_STRING || !jyt_string_value_length(journal_path_value)) {
      jyt_cstr_lease_close(&name_lease);
      jyt_runtime_error(ensure_if_running ? "Jobs.ensure journal_path must be a non-empty string" : "jobs.define journal_path must be a non-empty string");
      return jyt_llvm_box_value(jyt_nil());
    }
    journal_path = jyt_cstr_lease_open(&journal_lease, journal_path_value, "Jobs journal path");
    if (!journal_path) {
      jyt_cstr_lease_close(&name_lease);
      return jyt_llvm_box_value(jyt_nil());
    }
  }
  long native_count = jyt_worker_long_argument(count);
  long native_min_workers = jyt_worker_long_argument(min_workers);
  long native_max_workers = jyt_worker_long_argument(max_workers);
  long native_latency_target_ns = jyt_worker_long_argument(latency_target_ns);
  long native_capacity = jyt_worker_long_argument(capacity);
  long native_retries = jyt_worker_long_argument(retries);
  long native_result_capacity = jyt_worker_long_argument(result_capacity);
  long native_dead_letter_capacity = jyt_worker_long_argument(dead_letter_capacity);
  long native_backoff_ms = jyt_worker_long_argument(backoff_ms);
  long native_max_backoff_ms = jyt_worker_long_argument(max_backoff_ms);
  long native_idempotency_capacity = jyt_worker_long_argument(idempotency_capacity);
  long native_journal_compact_after = jyt_worker_long_argument(journal_compact_after);
  long native_partition_count = jyt_worker_long_argument(partition_count);
  long native_attempt_timeout_ns = jyt_worker_long_argument(attempt_timeout_ns);
  long native_scale_interval_ms = jyt_worker_long_argument(scale_interval_ms);
  long native_scale_down_idle_ms = jyt_worker_long_argument(scale_down_idle_ms);
  JytValue result = jyt_jobs_define_or_ensure_worker_common(
      name, worker_name, NULL, NULL, NULL, fn,
      native_count, native_min_workers, native_max_workers, native_latency_target_ns,
      native_capacity, native_retries, native_result_capacity, native_dead_letter_capacity,
      native_backoff_ms, native_max_backoff_ms, native_idempotency_capacity,
      journal_path, native_journal_compact_after,
      partition_name, NULL, NULL, NULL, partition_fn,
      native_partition_count, native_attempt_timeout_ns, 0,
      native_scale_interval_ms, native_scale_down_idle_ms, ensure_if_running);
  if (journal_path) jyt_cstr_lease_close(&journal_lease);
  jyt_cstr_lease_close(&name_lease);
  return jyt_llvm_box_value(result);
}

JytValue *jyt_llvm_jobs_define_boxed_name_v2(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             JytValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, JytLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms) {
  return jyt_llvm_jobs_define_or_ensure_boxed_name_common(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, scale_interval_ms, scale_down_idle_ms, 0);
}

JytValue *jyt_llvm_jobs_ensure_boxed_name_v2(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             JytValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, JytLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms) {
  return jyt_llvm_jobs_define_or_ensure_boxed_name_common(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, scale_interval_ms, scale_down_idle_ms, 1);
}

JytValue *jyt_llvm_jobs_define_boxed_name(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            JytValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns) {
  return jyt_llvm_jobs_define_boxed_name_v2(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, 0, 0);
}

JytValue *jyt_llvm_jobs_ensure_boxed_name(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            JytValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns) {
  return jyt_llvm_jobs_ensure_boxed_name_v2(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, 0, 0);
}

JytValue jyt_jobs_named_enqueue_builtin(JytValue descriptor, JytValue payload) {
  if (atomic_load_explicit(&jyt_jobs_cluster_active, memory_order_acquire) && !jyt_jobs_cluster_bypass) {
    JytValue routed = jyt_jobs_cluster_call("enqueue", jyt_value_clone(descriptor), jyt_value_clone(payload), jyt_nil());
    if (routed.kind != JYT_NIL) {
      jyt_value_release(descriptor);
      jyt_value_release(payload);
      return routed;
    }
    jyt_value_release(routed);
  }
  unsigned long id = jyt_named_job_id(descriptor);
  JytJobSlot *job = jyt_named_job_find(id);
  if (!job) { jyt_value_release(payload); return jyt_nil(); }

  long p_idx = jyt_named_job_partition_index(job, payload);
  if (jyt_jobs_pal_is_registered()) {
    pthread_mutex_lock(&job->mutex);
    if (job->state.kind != JYT_JSON) {
      pthread_mutex_unlock(&job->mutex);
      jyt_jobs_pal_init_slot(job);
      pthread_mutex_lock(&job->mutex);
    }
    int is_stopped = __atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0;
    JytJsonObject *begin_arg = jyt_json_object_new();
    jyt_json_object_set_take(begin_arg, "payload", jyt_value_copy_isolated(payload));
    jyt_json_object_set_take(begin_arg, "partition", jyt_int(p_idx));
    jyt_json_object_set_take(begin_arg, "stopped", jyt_bool(is_stopped));
    JytValue begin_res = jyt_jobs_pal_step_locked(job, "enqueue_begin", jyt_json_value_take(begin_arg));
    if (jyt_json_bool_field(begin_res, "duplicate")) {
      JytValue dup_out = jyt_jobs_pal_take_out_isolated(begin_res);
      pthread_mutex_unlock(&job->mutex);
      jyt_value_release(payload);
      return dup_out;
    }
    if (p_idx >= 0 && p_idx < job->partition_count) job->partition_enqueued[p_idx]++;
    int do_schedule = jyt_json_bool_field(begin_res, "schedule");
    long rid = jyt_json_long_field(begin_res, "receipt_id", 1);
    int journal_ok = jyt_json_bool_field(begin_res, "journal_ok");
    jyt_value_release(begin_res);
    JytNamedJobCompletion *completion = NULL;
    if (do_schedule) {
      completion = (JytNamedJobCompletion *)jyt_xmalloc(sizeof(JytNamedJobCompletion));
      completion->job = job;
      completion->receipt_id = (unsigned long)rid;
      completion->attempt = 1;
      completion->partition_index = p_idx;
      completion->payload = jyt_value_copy_isolated(payload);
    }
    pthread_mutex_unlock(&job->mutex);
    jyt_value_release(payload);
    int accepted = do_schedule && completion && jyt_named_job_schedule_attempt(completion);
    if (!accepted && completion) jyt_named_job_cancel_completion(completion);
    pthread_mutex_lock(&job->mutex);
    JytJsonObject *fin_arg = jyt_json_object_new();
    jyt_json_object_set_take(fin_arg, "receipt_id", jyt_int(rid));
    jyt_json_object_set_take(fin_arg, "accepted", jyt_bool(accepted));
    jyt_json_object_set_take(fin_arg, "journal_ok", jyt_bool(journal_ok));
    jyt_json_object_set_take(fin_arg, "stopped", jyt_bool(__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0));
    jyt_json_object_set_take(fin_arg, "partition", jyt_int(p_idx));
    JytValue fin_res = jyt_jobs_pal_step_locked(job, "enqueue_finish", jyt_json_value_take(fin_arg));
    JytValue receipt_out = jyt_jobs_pal_take_out_isolated(fin_res);
    pthread_mutex_unlock(&job->mutex);
    return receipt_out;
  }

  /* Minimal fallback for standalone C harnesses. */
  pthread_mutex_lock(&job->mutex);
  JytJobFallbackReceipt *rec = (JytJobFallbackReceipt *)jyt_xmalloc(sizeof(JytJobFallbackReceipt));
  memset(rec, 0, sizeof(*rec));
  rec->id = job->fallback_next_id++;
  rec->accepted = !__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE);
  rec->value = jyt_nil();
  rec->next = job->fallback_head;
  job->fallback_head = rec;
  unsigned long rid = rec->id;
  JytNamedJobCompletion *completion = NULL;
  if (rec->accepted) {
    completion = (JytNamedJobCompletion *)jyt_xmalloc(sizeof(JytNamedJobCompletion));
    completion->job = job;
    completion->receipt_id = rid;
    completion->attempt = 1;
    completion->partition_index = p_idx;
    completion->payload = jyt_value_copy_isolated(payload);
  }
  pthread_mutex_unlock(&job->mutex);
  jyt_value_release(payload);
  int accepted = completion && jyt_named_job_schedule_attempt(completion);
  if (!accepted && completion) jyt_named_job_cancel_completion(completion);
  pthread_mutex_lock(&job->mutex);
  if (!accepted) {
    rec->accepted = 0;
    rec->done = 1;
    rec->error = jyt_strdup("queue_full");
    pthread_cond_broadcast(&job->cond);
  }
  JytJsonObject *receipt = jyt_json_object_new();
  jyt_json_object_set_take(receipt, "kind", jyt_string("job_receipt"));
  jyt_json_object_set_take(receipt, "job", jyt_string(job->name));
  jyt_json_object_set_take(receipt, "id", jyt_int((long)rid));
  jyt_json_object_set_take(receipt, "status", jyt_string(accepted ? "queued" : "rejected"));
  jyt_json_object_set_take(receipt, "accepted", jyt_bool(accepted));
  jyt_json_object_set_take(receipt, "duplicate", jyt_bool(0));
  jyt_json_object_set_take(receipt, "retries", jyt_int(job->max_retries));
  pthread_mutex_unlock(&job->mutex);
  return jyt_json_value_take(receipt);
}

static unsigned long jyt_named_receipt_id(JytValue receipt) {
  if (receipt.kind == JYT_INT) return (unsigned long)(receipt.as.int_value > 0 ? receipt.as.int_value : 0);
  if (receipt.kind != JYT_JSON) { jyt_value_release(receipt); return 0; }
  JytValue id = jyt_json_get_key(receipt, "id");
  unsigned long out = id.kind == JYT_INT && id.as.int_value > 0 ? (unsigned long)id.as.int_value : 0;
  jyt_value_release(id);
  return out;
}

static JytValue jyt_job_unknown_result_value(const char *job_name) {
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("job_result"));
  jyt_json_object_set_take(out, "job", jyt_string(job_name ? job_name : ""));
  jyt_json_object_set_take(out, "id", jyt_int(0));
  jyt_json_object_set_take(out, "attempts", jyt_int(0));
  jyt_json_object_set_take(out, "status", jyt_string("unknown"));
  jyt_json_object_set_take(out, "ok", jyt_bool(0));
  jyt_json_object_set_take(out, "error", jyt_string("unknown_receipt"));
  return jyt_json_value_take(out);
}

JytValue jyt_jobs_named_result_builtin(JytValue descriptor, JytValue receipt, JytValue timeout_ms) {
  if (atomic_load_explicit(&jyt_jobs_cluster_active, memory_order_acquire) && !jyt_jobs_cluster_bypass) {
    JytValue routed = jyt_jobs_cluster_call("result", jyt_value_clone(descriptor), jyt_value_clone(receipt), jyt_value_clone(timeout_ms));
    if (routed.kind != JYT_NIL) {
      jyt_value_release(descriptor);
      jyt_value_release(receipt);
      jyt_value_release(timeout_ms);
      return routed;
    }
    jyt_value_release(routed);
  }
  unsigned long id = jyt_named_job_id(descriptor);
  unsigned long receipt_id = jyt_named_receipt_id(receipt);
  long timeout = timeout_ms.kind == JYT_INT && timeout_ms.as.int_value > 0 ? timeout_ms.as.int_value : 0;
  jyt_value_release(timeout_ms);
  JytJobSlot *job = jyt_named_job_find(id);
  if (!job) return jyt_job_unknown_result_value("");

  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += timeout / 1000;
  deadline.tv_nsec += (long)(timeout % 1000) * 1000000L;
  if (deadline.tv_nsec >= 1000000000L) {
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
  }

  pthread_mutex_lock(&job->mutex);
  if (jyt_jobs_pal_is_registered() && job->state.kind == JYT_JSON) {
    JytValue poll_res = jyt_jobs_pal_step_locked(job, "result_poll", jyt_int((long)receipt_id));
    int need_wait = jyt_json_bool_field(poll_res, "wait");
    if (need_wait && timeout > 0) {
      jyt_value_release(poll_res);
      pthread_mutex_unlock(&job->mutex);
      jyt_worker_before_blocking();
      pthread_mutex_lock(&job->mutex);
      for (;;) {
        poll_res = jyt_jobs_pal_step_locked(job, "result_poll", jyt_int((long)receipt_id));
        if (!jyt_json_bool_field(poll_res, "wait")) break;
        jyt_value_release(poll_res);
        int rc = pthread_cond_timedwait(&job->cond, &job->mutex, &deadline);
        if (rc == ETIMEDOUT) {
          poll_res = jyt_jobs_pal_step_locked(job, "result_poll", jyt_int((long)receipt_id));
          break;
        }
      }
    }
    JytValue out = jyt_jobs_pal_take_out_isolated(poll_res);
    pthread_mutex_unlock(&job->mutex);
    return out;
  }

  /* Minimal fallback for standalone C harnesses. */
  JytJobFallbackReceipt *rec = NULL;
  for (JytJobFallbackReceipt *it = job->fallback_head; it; it = it->next) {
    if (it->id == receipt_id) { rec = it; break; }
  }
  if (rec && rec->accepted && !rec->done && timeout > 0) {
    pthread_mutex_unlock(&job->mutex);
    jyt_worker_before_blocking();
    pthread_mutex_lock(&job->mutex);
    while (rec->accepted && !rec->done) {
      if (pthread_cond_timedwait(&job->cond, &job->mutex, &deadline) == ETIMEDOUT) break;
    }
  }
  if (!rec) {
    pthread_mutex_unlock(&job->mutex);
    return jyt_job_unknown_result_value(job->name);
  }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("job_result"));
  jyt_json_object_set_take(out, "job", jyt_string(job->name));
  jyt_json_object_set_take(out, "id", jyt_int((long)rec->id));
  jyt_json_object_set_take(out, "attempts", jyt_int(1));
  if (!rec->accepted) {
    jyt_json_object_set_take(out, "status", jyt_string("rejected"));
    jyt_json_object_set_take(out, "ok", jyt_bool(0));
    jyt_json_object_set_take(out, "error", jyt_string(rec->error ? rec->error : "queue_full"));
  } else if (!rec->done) {
    jyt_json_object_set_take(out, "status", jyt_string("timeout"));
    jyt_json_object_set_take(out, "ok", jyt_bool(0));
    jyt_json_object_set_take(out, "error", jyt_string("timeout"));
  } else if (rec->failed) {
    jyt_json_object_set_take(out, "status", jyt_string("failed"));
    jyt_json_object_set_take(out, "ok", jyt_bool(0));
    jyt_json_object_set_take(out, "error", jyt_string(rec->error ? rec->error : "worker_failed"));
  } else {
    jyt_json_object_set_take(out, "status", jyt_string("completed"));
    jyt_json_object_set_take(out, "ok", jyt_bool(1));
    jyt_json_object_set_take(out, "value", jyt_value_clone(rec->value));
  }
  pthread_mutex_unlock(&job->mutex);
  return jyt_json_value_take(out);
}

JytValue jyt_jobs_pal_wait_result_borrowed(JytValue descriptor, JytValue receipt, JytValue timeout_ms) {
  return jyt_jobs_named_result_builtin(jyt_value_clone(descriptor), jyt_value_clone(receipt), jyt_value_clone(timeout_ms));
}

JytValue *jyt_llvm_jobs_pal_wait_result_value(JytValue *job, JytValue *receipt, JytValue *timeout_ms) {
  return jyt_llvm_box_value(jyt_jobs_pal_wait_result_borrowed(
      job ? *job : jyt_nil(),
      receipt ? *receipt : jyt_int(0),
      timeout_ms ? *timeout_ms : jyt_int(0)));
}

JytValue jyt_jobs_pal_cancel_borrowed(JytValue descriptor, JytValue receipt) {
  if (atomic_load_explicit(&jyt_jobs_cluster_active, memory_order_acquire) && !jyt_jobs_cluster_bypass) {
    JytValue routed = jyt_jobs_cluster_call("cancel", jyt_value_clone(descriptor), jyt_value_clone(receipt), jyt_nil());
    if (routed.kind != JYT_NIL) return routed;
    jyt_value_release(routed);
  }
  unsigned long id = jyt_named_job_id(jyt_value_clone(descriptor));
  long rid = receipt.kind == JYT_INT && receipt.as.int_value > 0 ? receipt.as.int_value : 0;
  JytJobSlot *job = jyt_named_job_find(id);
  if (!job) {
    JytJsonObject *out = jyt_json_object_new();
    jyt_json_object_set_take(out, "kind", jyt_string("job_cancel"));
    jyt_json_object_set_take(out, "id", jyt_int(rid));
    jyt_json_object_set_take(out, "cancelled", jyt_bool(0));
    jyt_json_object_set_take(out, "status", jyt_string("unknown"));
    return jyt_json_value_take(out);
  }
  pthread_mutex_lock(&job->mutex);
  JytValue res = jyt_jobs_pal_step_locked(job, "cancel_request", jyt_int(rid));
  JytValue out = jyt_jobs_pal_take_out_isolated(res);
  /* L-ACT-17/27: graceful drain (default 5s, JYT_JOBS_CANCEL_GRACE_MS) followed by safepoint interrupt on active attempt. */
  if (rid > 0) {
    unsigned long long grace_ns = jyt_jobs_cancel_grace_ns();
    for (JytJobActiveAttempt *a = job->active_attempts; a; a = a->next) {
      if (a->receipt_id == (unsigned long)rid && !a->cancel_armed && a->deadline) {
        a->cancel_armed = 1;
        jyt_unit_deadline_arm_cancel_after(a->deadline, grace_ns, JYT_UNIT_REASON_CANCELLED);
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  return out;
}

JytValue *jyt_llvm_jobs_pal_cancel_value(JytValue *job, JytValue *receipt) {
  return jyt_llvm_box_value(jyt_jobs_pal_cancel_borrowed(job ? *job : jyt_nil(), receipt ? *receipt : jyt_int(0)));
}

JytValue jyt_jobs_pal_dead_letters_borrowed(JytValue descriptor) {
  if (atomic_load_explicit(&jyt_jobs_cluster_active, memory_order_acquire) && !jyt_jobs_cluster_bypass) {
    JytValue routed = jyt_jobs_cluster_call("dead_letters", jyt_value_clone(descriptor), jyt_nil(), jyt_nil());
    if (routed.kind != JYT_NIL) return routed;
    jyt_value_release(routed);
  }
  unsigned long id = jyt_named_job_id(jyt_value_clone(descriptor));
  JytJobSlot *job = jyt_named_job_find(id);
  if (!job) return jyt_json_empty_array();
  pthread_mutex_lock(&job->mutex);
  JytValue res = jyt_jobs_pal_step_locked(job, "dead_letters", jyt_nil());
  JytValue out = jyt_jobs_pal_take_out_isolated(res);
  pthread_mutex_unlock(&job->mutex);
  return out;
}

JytValue *jyt_llvm_jobs_pal_dead_letters_value(JytValue *job) {
  return jyt_llvm_box_value(jyt_jobs_pal_dead_letters_borrowed(job ? *job : jyt_nil()));
}

JytValue jyt_jobs_named_status_builtin(JytValue descriptor) {
  unsigned long id = jyt_named_job_id(descriptor);
  JytJobSlot *job = jyt_named_job_find(id);
  if (!job) return jyt_nil();
  JytValue pool_status = jyt_workers_status_builtin(jyt_value_clone(job->pool));
  pthread_mutex_lock(&job->mutex);
  JytJsonArray *partition_load = jyt_json_array_new();
  for (long i = 0; i < job->partition_count; i++) jyt_json_array_append_take(partition_load, jyt_int((long)job->partition_enqueued[i]));
  JytJsonObject *arg = jyt_json_object_new();
  jyt_json_object_set_take(arg, "pool", pool_status);
  jyt_json_object_set_take(arg, "partition_waits", jyt_int((long)job->partition_waits));
  jyt_json_object_set_take(arg, "partition_wait_max_ns", jyt_int((long)job->partition_wait_max_ns));
  jyt_json_object_set_take(arg, "partition_enqueued", jyt_json_array_value_take(partition_load));
  jyt_json_object_set_take(arg, "stopped", jyt_bool(__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0));
  JytValue res = jyt_jobs_pal_step_locked(job, "status", jyt_json_value_take(arg));
  JytValue out = jyt_jobs_pal_take_out_isolated(res);
  pthread_mutex_unlock(&job->mutex);
  return out;
}

JytValue jyt_jobs_named_stop_builtin(JytValue descriptor) {
  unsigned long id = jyt_named_job_id(descriptor);
  JytJobSlot *job = jyt_named_job_find(id);
  if (!job) return jyt_bool(0);
  pthread_mutex_lock(&job->mutex);
  __atomic_store_n(&job->stopped, 1, __ATOMIC_RELEASE);
  if (jyt_jobs_pal_is_registered() && job->state.kind == JYT_JSON) {
    jyt_value_release(jyt_jobs_pal_step_locked(job, "stop_mark", jyt_nil()));
  }
  {
    unsigned long long grace_ns = jyt_jobs_cancel_grace_ns();
    for (JytJobActiveAttempt *a = job->active_attempts; a; a = a->next) {
      if (!a->cancel_armed && a->deadline) {
        a->cancel_armed = 1;
        jyt_unit_deadline_arm_cancel_after(a->deadline, grace_ns, JYT_UNIT_REASON_CANCELLED);
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  jyt_named_job_cancel_pending_retries(job);
  return jyt_workers_stop_builtin(jyt_value_clone(job->pool));
}

JytValue jyt_jobs_test_clock_set_builtin(JytValue milliseconds) {
  long ms = milliseconds.kind == JYT_INT ? milliseconds.as.int_value : 0;
  jyt_value_release(milliseconds);
  if (ms < 0) ms = 0;
  pthread_mutex_lock(&jyt_jobs_test_clock_mutex);
  jyt_jobs_test_clock_enabled = 1;
  jyt_jobs_test_clock_ns = (unsigned long long)ms * 1000000ULL;
  pthread_mutex_unlock(&jyt_jobs_test_clock_mutex);
  jyt_stateless_worker_scaler_signal();
  pthread_mutex_lock(&jyt_named_job_retry_mutex);
  pthread_cond_broadcast(&jyt_named_job_retry_cond);
  pthread_mutex_unlock(&jyt_named_job_retry_mutex);
  return jyt_int(ms);
}

JytValue jyt_jobs_test_clock_advance_builtin(JytValue milliseconds) {
  long ms = milliseconds.kind == JYT_INT ? milliseconds.as.int_value : 0;
  jyt_value_release(milliseconds);
  if (ms < 0) ms = 0;
  pthread_mutex_lock(&jyt_jobs_test_clock_mutex);
  if (!jyt_jobs_test_clock_enabled) jyt_jobs_test_clock_enabled = 1;
  jyt_jobs_test_clock_ns += (unsigned long long)ms * 1000000ULL;
  unsigned long long now = jyt_jobs_test_clock_ns;
  pthread_mutex_unlock(&jyt_jobs_test_clock_mutex);
  jyt_stateless_worker_scaler_signal();
  pthread_mutex_lock(&jyt_named_job_retry_mutex);
  pthread_cond_broadcast(&jyt_named_job_retry_cond);
  pthread_mutex_unlock(&jyt_named_job_retry_mutex);
  return jyt_int((long)(now / 1000000ULL));
}

JytValue jyt_jobs_pal_test_clock_borrowed(JytValue action, JytValue milliseconds) {
  if (action.kind == JYT_INT && action.as.int_value == 1)
    return jyt_jobs_test_clock_advance_builtin(jyt_value_clone(milliseconds));
  return jyt_jobs_test_clock_set_builtin(jyt_value_clone(milliseconds));
}

JytValue *jyt_llvm_jobs_pal_test_clock_value(JytValue *action, JytValue *milliseconds) {
  return jyt_llvm_box_value(jyt_jobs_pal_test_clock_borrowed(
      action ? *action : jyt_int(0),
      milliseconds ? *milliseconds : jyt_int(0)));
}


JYT_RT_INTERNAL void jyt_named_jobs_cleanup(void) {
  pthread_mutex_lock(&jyt_named_jobs_mutex);
  JytJobSlot *job = jyt_named_jobs;
  jyt_named_jobs = NULL;
  pthread_mutex_unlock(&jyt_named_jobs_mutex);
  while (job) {
    JytJobSlot *next = job->next;
    JytJobFallbackReceipt *rec = job->fallback_head;
    while (rec) {
      JytJobFallbackReceipt *rec_next = rec->next;
      jyt_value_release(rec->value);
      free(rec->error);
      free(rec);
      rec = rec_next;
    }
    jyt_value_release(job->state);
    jyt_value_release(job->pool);
    pthread_cond_destroy(&job->cond);
    pthread_mutex_destroy(&job->mutex);
    free(job->name);
    free(job->worker_name);
    free(job->journal_path);
    free(job->partition_name);
    if (job->partition_context_free && job->partition_context) job->partition_context_free(job->partition_context);
    for (long i = 0; i < job->partition_count; i++) pthread_mutex_destroy(&job->partition_mutexes[i]);
    free(job->partition_mutexes);
    free(job->partition_enqueued);
    free(job);
    job = next;
  }
  pthread_mutex_lock(&jyt_jobs_pal_mutex);
  jyt_value_release(jyt_jobs_pal_step_fn);
  jyt_jobs_pal_step_fn = jyt_nil();
  jyt_jobs_pal_invoker = NULL;
  atomic_store_explicit(&jyt_jobs_pal_ready, 0, memory_order_release);
  pthread_mutex_unlock(&jyt_jobs_pal_mutex);
}

JYT_RT_INTERNAL void jyt_stateless_worker_pools_prepare_shutdown(void) {
  pthread_mutex_lock(&jyt_stateless_worker_pools_mutex);
  for (JytStatelessWorkerPool *pool = jyt_stateless_worker_pools; pool; pool = pool->next) {
    pthread_mutex_lock(&pool->mutex);
    pool->closed = 1;
    JytWorkerTask *task = pool->head;
    pool->head = NULL;
    pool->tail = NULL;
    pool->queued = 0;
    pthread_mutex_unlock(&pool->mutex);
    while (task) {
      JytWorkerTask *next = task->next;
      jyt_value_release(task->message);
      if (task->cancel) task->cancel(task->completion_context);
      free(task);
      task = next;
    }
  }
  pthread_mutex_unlock(&jyt_stateless_worker_pools_mutex);
}

typedef struct JytMapParallelBatch {
  JytValue *inputs;
  JytValue *results;
  JytValue *fn_copies;
  unsigned char *fn_in_use;
  size_t fn_slots;
  long pass_index;
  size_t count;
  size_t chunk_size;
  size_t next_index;
  size_t completed;
  int raw_mode;
  size_t *finish_order;
  size_t finish_cursor;
  int has_failure;
  JytFailureKind failure_kind;
  char *failure_reason;
  struct JytMapParallelBatch *next;
} JytMapParallelBatch;

#define JYT_MAP_PARALLEL_MAX_THREADS 128u
static pthread_mutex_t jyt_map_parallel_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_map_parallel_work_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t jyt_map_parallel_done_cond = PTHREAD_COND_INITIALIZER;
static pthread_t jyt_map_parallel_threads[JYT_MAP_PARALLEL_MAX_THREADS];
static size_t jyt_map_parallel_live = 0;
static int jyt_map_parallel_stopping = 0;
static JytMapParallelBatch *jyt_map_parallel_head = NULL;

static JytValue jyt_map_parallel_run_raw_item(JytValue *fn_copy, JytValue item_val,
                                              int *failed_out, JytFailureKind *fkind_out, char **freason_out) {
  JytValue *volatile item_box = NULL;
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  jyt_runtime_error_silence_push();
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    if (item_box) jyt_llvm_release_value_ptr(item_box);
    *failed_out = 1;
    *fkind_out = jyt_runtime_last_failure_kind();
    *freason_out = jyt_runtime_failure_reason();
    return jyt_nil();
  }
  item_box = jyt_llvm_box_value(item_val);
  JytCallable *def = (fn_copy && fn_copy->kind == JYT_CALLABLE) ? fn_copy->as.callable_value : NULL;
  long bound = fn_copy ? jyt_callable_bound_count(*fn_copy) : 0;
  JytValue *argv[1] = { item_box };
  JytValue *ret_box = NULL;
  if (def && def->entry != NULL && def->binding == JYT_CALLABLE_BINDS_BY_POSITION &&
      def->arity == 1 && bound == 0) {
    ret_box = def->entry(argv, 1);
  } else {
    ret_box = jyt_llvm_callable_call_value(fn_copy, "Streams", argv, 1);
  }
  jyt_llvm_release_value_ptr(item_box);
  item_box = NULL;
  JytValue raw = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
  jyt_runtime_error_silence_pop();
  jyt_runtime_recovery_pop(&recovery, 0);
  *failed_out = 0;
  return raw;
}

static JytValue jyt_map_parallel_run_item(JytValue *fn_copy, JytValue item_val, long idx, int pass_index) {
  JytValue *volatile item_box = NULL;
  JytValue *volatile idx_box = NULL;
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  jyt_runtime_error_silence_push();
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    if (item_box) jyt_llvm_release_value_ptr(item_box);
    if (idx_box) jyt_llvm_release_value_ptr(idx_box);
    char *reason = jyt_runtime_failure_reason();
    JytValue failed = jyt_result_error_cstr(jyt_failure_kind_name(jyt_runtime_last_failure_kind()), reason);
    free(reason);
    return failed;
  }
  item_box = jyt_llvm_box_value(item_val);
  JytValue *argv[2] = { item_box, NULL };
  long argc = 1;
  if (pass_index) {
    idx_box = jyt_llvm_int_value((int64_t)idx);
    argv[1] = idx_box;
    argc = 2;
  }
  JytValue *ret_box = jyt_llvm_callable_call_value(fn_copy, "Workers.map_parallel", argv, argc);
  jyt_llvm_release_value_ptr(item_box);
  item_box = NULL;
  if (idx_box) {
    jyt_llvm_release_value_ptr(idx_box);
    idx_box = NULL;
  }
  JytValue raw = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
  jyt_runtime_error_silence_pop();
  jyt_runtime_recovery_pop(&recovery, 0);
  if (jyt_object_kind_is(raw, "result")) return raw;
  return jyt_result_ok_take(raw);
}

static int jyt_map_parallel_claim_locked(JytMapParallelBatch **batch_out, size_t *start_out, size_t *end_out, size_t *slot_out) {
  for (JytMapParallelBatch *b = jyt_map_parallel_head; b; b = b->next) {
    if (b->next_index < b->count && !b->has_failure) {
      for (size_t s = 0; s < b->fn_slots; s++) {
        if (!b->fn_in_use[s]) {
          b->fn_in_use[s] = 1;
          size_t chunk = b->chunk_size > 0 ? b->chunk_size : 1u;
          size_t start = b->next_index;
          size_t rem = b->count - start;
          size_t take = rem < chunk ? rem : chunk;
          b->next_index = start + take;
          *batch_out = b;
          *start_out = start;
          *end_out = start + take;
          *slot_out = s;
          return 1;
        }
      }
    }
  }
  return 0;
}

static void jyt_map_parallel_exec_range(JytMapParallelBatch *batch, JytValue *fn_ptr, size_t start, size_t end) {
  int pass_idx = (int)batch->pass_index;
  int raw_mode = batch->raw_mode;
  JytValue local_items[64];
  size_t span = end - start;
  for (size_t k = 0; k < span; k++) {
    local_items[k] = batch->inputs[start + k];
    batch->inputs[start + k] = jyt_nil();
  }
  pthread_mutex_unlock(&jyt_map_parallel_mutex);

  JytValue local_res[64];
  int item_failed = 0;
  JytFailureKind fkind = JYT_FAILURE_NATIVE;
  char *freason = NULL;
  size_t ran = 0;
  for (size_t k = 0; k < span; k++) {
    if (raw_mode) {
      local_res[k] = jyt_map_parallel_run_raw_item(fn_ptr, local_items[k], &item_failed, &fkind, &freason);
      ran++;
      if (item_failed) {
        for (size_t r = k + 1; r < span; r++) jyt_value_release(local_items[r]);
        break;
      }
    } else {
      local_res[k] = jyt_map_parallel_run_item(fn_ptr, local_items[k], (long)(start + k), pass_idx);
      ran++;
    }
  }

  pthread_mutex_lock(&jyt_map_parallel_mutex);
  for (size_t k = 0; k < ran; k++) {
    size_t idx = start + k;
    batch->results[idx] = local_res[k];
    if (batch->finish_order) {
      batch->finish_order[batch->finish_cursor++] = idx;
    }
  }
  if (item_failed && !batch->has_failure) {
    batch->has_failure = 1;
    batch->failure_kind = fkind;
    batch->failure_reason = freason;
    freason = NULL;
  }
  free(freason);
  batch->completed += span;
}

static void *jyt_map_parallel_worker_main(void *arg) {
  (void)arg;
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  int idle_collected = 1;
  pthread_mutex_lock(&jyt_map_parallel_mutex);
  for (;;) {
    JytMapParallelBatch *batch = NULL;
    size_t start = 0, end = 0, slot = 0;
    if (!jyt_map_parallel_stopping && jyt_map_parallel_claim_locked(&batch, &start, &end, &slot)) {
      JytValue *fn_ptr = &batch->fn_copies[slot];
      jyt_map_parallel_exec_range(batch, fn_ptr, start, end);
      idle_collected = 0;
      batch->fn_in_use[slot] = 0;
      if (batch->completed >= batch->count || batch->has_failure) {
        pthread_cond_broadcast(&jyt_map_parallel_done_cond);
      } else if (batch->next_index < batch->count) {
        pthread_cond_signal(&jyt_map_parallel_work_cond);
      }
      continue;
    }
    if (jyt_map_parallel_stopping) break;
    if (!idle_collected) {
      idle_collected = 1;
      pthread_mutex_unlock(&jyt_map_parallel_mutex);
      jyt_thread_idle_collect();
      pthread_mutex_lock(&jyt_map_parallel_mutex);
      continue;
    }
    pthread_cond_wait(&jyt_map_parallel_work_cond, &jyt_map_parallel_mutex);
  }
  pthread_mutex_unlock(&jyt_map_parallel_mutex);
  return NULL;
}

static void jyt_map_parallel_ensure_threads_locked(size_t wanted) {
  if (jyt_map_parallel_stopping) return;
  if (wanted > JYT_MAP_PARALLEL_MAX_THREADS) wanted = JYT_MAP_PARALLEL_MAX_THREADS;
  if (wanted > jyt_map_parallel_live) {
    atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
    const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);
    while (jyt_map_parallel_live < wanted) {
      pthread_t tid;
      if (pthread_create(&tid, attr, jyt_map_parallel_worker_main, NULL) != 0) break;
      jyt_map_parallel_threads[jyt_map_parallel_live++] = tid;
    }
  }
}

static void jyt_map_parallel_pool_shutdown(void) {
  pthread_t to_join[JYT_MAP_PARALLEL_MAX_THREADS];
  size_t count = 0;
  pthread_mutex_lock(&jyt_map_parallel_mutex);
  if (jyt_map_parallel_live > 0) {
    jyt_map_parallel_stopping = 1;
    count = jyt_map_parallel_live;
    memcpy(to_join, jyt_map_parallel_threads, count * sizeof(pthread_t));
    jyt_map_parallel_live = 0;
    pthread_cond_broadcast(&jyt_map_parallel_work_cond);
  }
  pthread_mutex_unlock(&jyt_map_parallel_mutex);
  for (size_t i = 0; i < count; i++) pthread_join(to_join[i], NULL);
}

JytValue *jyt_llvm_workers_map_parallel_value(JytValue *items_box, JytValue *fn_box, long concurrency) {
  jyt_turn_flush_sends();
  JytValue items_v = items_box ? *items_box : jyt_nil();
  JytValue fn_v = fn_box ? *fn_box : jyt_nil();
  if (items_v.kind != JYT_ARRAY || !items_v.as.array_value) {
    jyt_runtime_error("Workers.map_parallel expects an Array of items");
    return jyt_llvm_nil_value();
  }
  if (fn_v.kind != JYT_CALLABLE || !fn_v.as.callable_value) {
    jyt_runtime_error("Workers.map_parallel expects a callable function");
    return jyt_llvm_nil_value();
  }
  long min_pos = -1, max_pos = -1;
  jyt_callable_positional_range(fn_v, &min_pos, &max_pos);
  if (min_pos > 2 || max_pos < 1) {
    jyt_runtime_error("Workers.map_parallel callable must accept 1 or 2 arguments");
    return jyt_llvm_nil_value();
  }
  JytJsonArray *arr = items_v.as.array_value;
  size_t count = arr->count;
  if (count == 0) {
    return jyt_llvm_box_value(jyt_json_empty_array());
  }
  size_t default_conc = jyt_default_worker_count();
  if (default_conc < 1) default_conc = 4;
  size_t eff_conc = concurrency > 0 ? (size_t)concurrency : default_conc;
  if (eff_conc > count) eff_conc = count;
  if (eff_conc > JYT_MAP_PARALLEL_MAX_THREADS) eff_conc = JYT_MAP_PARALLEL_MAX_THREADS;

  int pass_index = (max_pos >= 2) ? 1 : 0;
  if (eff_conc == 1) {
    JytJsonArray *out = jyt_json_array_new();
    jyt_json_array_resize_storage(out, count, JYT_ARRAY_REPR_BOXED);
    JytValue local_fn = jyt_value_copy_isolated(fn_v);
    for (size_t i = 0; i < count; i++) {
      JytValue elem = jyt_json_array_clone_elem(arr, i);
      jyt_json_array_append_take(out, jyt_map_parallel_run_item(&local_fn, elem, (long)i, pass_index));
    }
    jyt_value_release(local_fn);
    return jyt_llvm_box_value(jyt_json_array_value_take(out));
  }

  JytMapParallelBatch batch;
  memset(&batch, 0, sizeof(batch));
  batch.count = count;
  batch.fn_slots = eff_conc;
  batch.pass_index = pass_index;
  size_t csz = count / (eff_conc * 4u);
  if (csz < 1u) csz = 1u;
  if (csz > 64u) csz = 64u;
  batch.chunk_size = csz;
  batch.inputs = (JytValue *)jyt_xmalloc(sizeof(JytValue) * count);
  batch.results = (JytValue *)jyt_xmalloc(sizeof(JytValue) * count);
  batch.fn_copies = (JytValue *)jyt_xmalloc(sizeof(JytValue) * eff_conc);
  batch.fn_in_use = (unsigned char *)calloc(eff_conc, 1);
  for (size_t i = 0; i < count; i++) {
    int elem_rel = 0;
    JytValue elem = jyt_json_array_borrow_elem(arr, i, &elem_rel);
    batch.inputs[i] = jyt_value_copy_isolated(elem);
    if (elem_rel) jyt_value_release(elem);
    batch.results[i] = jyt_nil();
  }
  for (size_t s = 0; s < eff_conc; s++) {
    batch.fn_copies[s] = jyt_value_copy_isolated(fn_v);
  }
  JytValue caller_fn = jyt_value_copy_isolated(fn_v);

  jyt_worker_before_blocking();
  pthread_mutex_lock(&jyt_map_parallel_mutex);
  jyt_map_parallel_ensure_threads_locked(eff_conc);
  JytMapParallelBatch **tail = &jyt_map_parallel_head;
  while (*tail) tail = &(*tail)->next;
  *tail = &batch;
  pthread_cond_broadcast(&jyt_map_parallel_work_cond);

  while (batch.completed < count) {
    if (batch.next_index < count) {
      size_t start = batch.next_index;
      size_t rem = count - start;
      size_t take = rem < batch.chunk_size ? rem : batch.chunk_size;
      batch.next_index = start + take;
      jyt_map_parallel_exec_range(&batch, &caller_fn, start, start + take);
      if (batch.completed >= count) pthread_cond_broadcast(&jyt_map_parallel_done_cond);
      continue;
    }
    pthread_cond_wait(&jyt_map_parallel_done_cond, &jyt_map_parallel_mutex);
  }
  JytMapParallelBatch **unlink_p = &jyt_map_parallel_head;
  while (*unlink_p && *unlink_p != &batch) unlink_p = &(*unlink_p)->next;
  if (*unlink_p) *unlink_p = batch.next;
  pthread_mutex_unlock(&jyt_map_parallel_mutex);

  jyt_value_release(caller_fn);
  for (size_t s = 0; s < eff_conc; s++) jyt_value_release(batch.fn_copies[s]);
  for (size_t i = 0; i < count; i++) jyt_value_release(batch.inputs[i]);
  JytJsonArray *out = jyt_json_array_new();
  jyt_json_array_resize_storage(out, count, JYT_ARRAY_REPR_BOXED);
  for (size_t i = 0; i < count; i++) {
    JytValue isolated_res = jyt_value_copy_isolated(batch.results[i]);
    jyt_value_release(batch.results[i]);
    jyt_json_array_append_take(out, isolated_res);
  }
  free(batch.inputs);
  free(batch.results);
  free(batch.fn_copies);
  free(batch.fn_in_use);
  return jyt_llvm_box_value(jyt_json_array_value_take(out));
}

JYT_RT_INTERNAL void jyt_stateless_worker_pools_cleanup(void) {
  jyt_map_parallel_pool_shutdown();
  pthread_mutex_lock(&jyt_stateless_worker_pools_mutex);
  JytStatelessWorkerPool *pool = jyt_stateless_worker_pools;
  jyt_stateless_worker_pools = NULL;
  pthread_mutex_unlock(&jyt_stateless_worker_pools_mutex);
  while (pool) {
    JytStatelessWorkerPool *next = pool->next;
    for (long i = 0; i < pool->max_workers; i++) jyt_value_release(pool->actors[i]);
    free(pool->actors);
    free(pool->live);
    free(pool->idle);
    free(pool->decision_log);
    if (pool->context_free && pool->context) pool->context_free(pool->context);
    free(pool->name);
    pthread_mutex_destroy(&pool->mutex);
    free(pool);
    pool = next;
  }
}



JYT_RT_INTERNAL void jyt_workers_jobs_reset_init_state(void) {
  if (!jyt_named_job_retry_started) jyt_named_job_retry_stopping = 0;
  if (jyt_map_parallel_live == 0) jyt_map_parallel_stopping = 0;
}

/* ---- v614a S3: Work-Stealing Micro-Batched Parallel Streams & Zero-Sleep Job Stages ---- */

static JytValue jyt_stream_build_entry(long seq, JytValue val, long group, long window) {
  JytJsonObject *obj = jyt_json_object_new();
  jyt_json_object_set_take(obj, "sequence", jyt_int(seq));
  jyt_json_object_set_take(obj, "value", val);
  jyt_json_object_set_take(obj, "reorder_group", jyt_int(group));
  jyt_json_object_set_take(obj, "reorder_limit", jyt_int(window));
  return jyt_json_value_take(obj);
}

JytValue *jyt_llvm_streams_stage_parallel_value(JytValue *entries_box, JytValue *callable_box,
                                                JytValue *kind_box, long workers, long ordered) {
  jyt_turn_flush_sends();
  if (workers < 1) {
    jyt_runtime_error("stream workers must be at least 1");
    return jyt_llvm_nil_value();
  }
  if (!entries_box || entries_box->kind != JYT_ARRAY || !entries_box->as.array_value) {
    jyt_runtime_error("Streams stage expects an Array of stream entries");
    return jyt_llvm_nil_value();
  }
  if (!callable_box || callable_box->kind != JYT_CALLABLE || !callable_box->as.callable_value) {
    jyt_runtime_error("Streams stage expects a callable");
    return jyt_llvm_nil_value();
  }
  int stage_mode = 0; /* 0 = map, 1 = filter, 2 = each */
  if (kind_box && kind_box->kind == JYT_STRING) {
    if (jyt_string_value_compare_cstr(kind_box, "filter") == 0) stage_mode = 1;
    else if (jyt_string_value_compare_cstr(kind_box, "each") == 0) stage_mode = 2;
  }

  JytJsonArray *in_arr = entries_box->as.array_value;
  size_t total = in_arr->count;
  if (total == 0) return jyt_llvm_box_value(jyt_json_empty_array());

  size_t eff_workers = (size_t)workers;
  if (eff_workers > JYT_MAP_PARALLEL_MAX_THREADS) eff_workers = JYT_MAP_PARALLEL_MAX_THREADS;
  size_t window = eff_workers * 64u;
  if (window < 4u) window = 4u;

  JytJsonArray *out_arr = jyt_json_array_new();
  jyt_json_array_resize_storage(out_arr, total, JYT_ARRAY_REPR_BOXED);

  size_t offset = 0;
  long group = 0;
  while (offset < total) {
    size_t bcount = total - offset;
    if (bcount > window) bcount = window;
    size_t conc = eff_workers < bcount ? eff_workers : bcount;

    long *seqs = (long *)jyt_xmalloc(sizeof(long) * bcount);
    JytValue *orig_vals = (JytValue *)jyt_xmalloc(sizeof(JytValue) * bcount);
    for (size_t i = 0; i < bcount; i++) {
      int entry_rel = 0;
      JytValue entry = jyt_json_array_borrow_elem(in_arr, offset + i, &entry_rel);
      seqs[i] = entry.kind == JYT_JSON ? jyt_json_long_field(entry, "sequence", (long)(offset + i)) : (long)(offset + i);
      JytValue v = entry.kind == JYT_JSON ? jyt_json_get_key_borrowed(&entry, "value") : jyt_value_clone(entry);
      if (entry_rel) jyt_value_release(entry);
      orig_vals[i] = v;
    }

    if (conc == 1u) {
      JytValue local_fn = jyt_value_copy_isolated(*callable_box);
      int failed = 0;
      JytFailureKind fkind = JYT_FAILURE_NATIVE;
      char *freason = NULL;
      for (size_t i = 0; i < bcount; i++) {
        JytValue res = jyt_map_parallel_run_raw_item(&local_fn, jyt_value_clone(orig_vals[i]), &failed, &fkind, &freason);
        if (failed) {
          jyt_value_release(local_fn);
          for (size_t j = 0; j < bcount; j++) jyt_value_release(orig_vals[j]);
          free(orig_vals);
          free(seqs);
          jyt_json_array_release(out_arr);
          char msg[256];
          snprintf(msg, sizeof(msg), "%s", freason ? freason : "stream stage failed");
          free(freason);
          jyt_runtime_fail(fkind, msg);
          return jyt_llvm_nil_value();
        }
        if (stage_mode == 1) {
          int keep = (res.kind == JYT_BOOL && res.as.bool_value) || (res.kind != JYT_BOOL && res.kind != JYT_NIL);
          jyt_value_release(res);
          if (keep) {
            jyt_json_array_append_take(out_arr, jyt_stream_build_entry(seqs[i], orig_vals[i], group, (long)window));
            orig_vals[i] = jyt_nil();
          }
        } else if (stage_mode == 2) {
          jyt_value_release(res);
          jyt_json_array_append_take(out_arr, jyt_stream_build_entry(seqs[i], orig_vals[i], group, (long)window));
          orig_vals[i] = jyt_nil();
        } else {
          jyt_json_array_append_take(out_arr, jyt_stream_build_entry(seqs[i], res, group, (long)window));
        }
      }
      jyt_value_release(local_fn);
      for (size_t j = 0; j < bcount; j++) jyt_value_release(orig_vals[j]);
      free(orig_vals);
      free(seqs);
      offset += bcount;
      group++;
      continue;
    }

    JytMapParallelBatch batch;
    memset(&batch, 0, sizeof(batch));
    batch.count = bcount;
    batch.fn_slots = conc;
    batch.raw_mode = 1;
    size_t csz = bcount / (conc * 4u);
    if (csz < 1u) csz = 1u;
    if (csz > 64u) csz = 64u;
    batch.chunk_size = csz;
    batch.inputs = (JytValue *)jyt_xmalloc(sizeof(JytValue) * bcount);
    batch.results = (JytValue *)jyt_xmalloc(sizeof(JytValue) * bcount);
    batch.fn_copies = (JytValue *)jyt_xmalloc(sizeof(JytValue) * conc);
    batch.fn_in_use = (unsigned char *)calloc(conc, 1);
    if (!ordered) {
      batch.finish_order = (size_t *)jyt_xmalloc(sizeof(size_t) * bcount);
    }
    for (size_t i = 0; i < bcount; i++) {
      batch.inputs[i] = jyt_value_copy_isolated(orig_vals[i]);
      batch.results[i] = jyt_nil();
    }
    for (size_t s = 0; s < conc; s++) {
      batch.fn_copies[s] = jyt_value_copy_isolated(*callable_box);
    }
    JytValue caller_fn = jyt_value_copy_isolated(*callable_box);

    jyt_worker_before_blocking();
    pthread_mutex_lock(&jyt_map_parallel_mutex);
    /* Spawn conc worker threads so unordered skew stages with conc workers run all conc items concurrently without caller serialization. */
    jyt_map_parallel_ensure_threads_locked(conc);
    JytMapParallelBatch **tail = &jyt_map_parallel_head;
    while (*tail) tail = &(*tail)->next;
    *tail = &batch;
    pthread_cond_broadcast(&jyt_map_parallel_work_cond);

    while (batch.completed < bcount && !batch.has_failure) {
      if (ordered && batch.next_index < bcount) {
        size_t start = batch.next_index;
        size_t rem = bcount - start;
        size_t take = rem < batch.chunk_size ? rem : batch.chunk_size;
        batch.next_index = start + take;
        jyt_map_parallel_exec_range(&batch, &caller_fn, start, start + take);
        if (batch.completed >= bcount || batch.has_failure) pthread_cond_broadcast(&jyt_map_parallel_done_cond);
        continue;
      }
      pthread_cond_wait(&jyt_map_parallel_done_cond, &jyt_map_parallel_mutex);
    }
    /* Wait for any in-flight worker slots on this batch to finish before unlinking stack batch! */
    for (;;) {
      int any_busy = 0;
      for (size_t s = 0; s < conc; s++) {
        if (batch.fn_in_use[s]) { any_busy = 1; break; }
      }
      if (!any_busy) break;
      pthread_cond_wait(&jyt_map_parallel_done_cond, &jyt_map_parallel_mutex);
    }
    JytMapParallelBatch **unlink_p = &jyt_map_parallel_head;
    while (*unlink_p && *unlink_p != &batch) unlink_p = &(*unlink_p)->next;
    if (*unlink_p) *unlink_p = batch.next;
    pthread_mutex_unlock(&jyt_map_parallel_mutex);

    jyt_value_release(caller_fn);
    for (size_t s = 0; s < conc; s++) jyt_value_release(batch.fn_copies[s]);
    for (size_t i = 0; i < bcount; i++) jyt_value_release(batch.inputs[i]);

    if (batch.has_failure) {
      JytFailureKind fk = batch.failure_kind;
      char msg[256];
      snprintf(msg, sizeof(msg), "%s", batch.failure_reason ? batch.failure_reason : "stream stage failed");
      free(batch.failure_reason);
      for (size_t i = 0; i < bcount; i++) {
        jyt_value_release(batch.results[i]);
        jyt_value_release(orig_vals[i]);
      }
      free(batch.inputs); free(batch.results); free(batch.fn_copies); free(batch.fn_in_use); free(batch.finish_order);
      free(orig_vals); free(seqs);
      jyt_json_array_release(out_arr);
      jyt_runtime_fail(fk, msg);
      return jyt_llvm_nil_value();
    }

    size_t emit_n = ordered ? bcount : batch.finish_cursor;
    for (size_t k = 0; k < emit_n; k++) {
      size_t idx = ordered ? k : batch.finish_order[k];
      JytValue res = jyt_value_copy_isolated(batch.results[idx]);
      jyt_value_release(batch.results[idx]);
      batch.results[idx] = jyt_nil();
      if (stage_mode == 1) {
        int keep = (res.kind == JYT_BOOL && res.as.bool_value) || (res.kind != JYT_BOOL && res.kind != JYT_NIL);
        jyt_value_release(res);
        if (keep) {
          jyt_json_array_append_take(out_arr, jyt_stream_build_entry(seqs[idx], orig_vals[idx], group, (long)window));
          orig_vals[idx] = jyt_nil();
        }
      } else if (stage_mode == 2) {
        jyt_value_release(res);
        jyt_json_array_append_take(out_arr, jyt_stream_build_entry(seqs[idx], orig_vals[idx], group, (long)window));
        orig_vals[idx] = jyt_nil();
      } else {
        jyt_json_array_append_take(out_arr, jyt_stream_build_entry(seqs[idx], res, group, (long)window));
      }
    }
    for (size_t i = 0; i < bcount; i++) {
      jyt_value_release(batch.results[i]);
      jyt_value_release(orig_vals[i]);
    }
    free(batch.inputs); free(batch.results); free(batch.fn_copies); free(batch.fn_in_use); free(batch.finish_order);
    free(orig_vals); free(seqs);
    offset += bcount;
    group++;
  }
  return jyt_llvm_box_value(jyt_json_array_value_take(out_arr));
}

JytValue *jyt_llvm_jobs_enqueue_wait_value(JytValue *job_box, JytValue *payload_box, long timeout_ms) {
  JytValue job_v = job_box ? *job_box : jyt_nil();
  JytValue pay_v = payload_box ? *payload_box : jyt_nil();
  unsigned long long deadline = timeout_ms > 0 ? jyt_now_ns() + (unsigned long long)timeout_ms * 1000000ULL : 0ULL;
  for (;;) {
    JytValue receipt = jyt_jobs_named_enqueue_builtin(jyt_value_clone(job_v), jyt_value_clone(pay_v));
    if (jyt_json_bool_field(receipt, "accepted")) {
      return jyt_llvm_box_value(receipt);
    }
    JytValue status = jyt_jobs_named_status_builtin(jyt_value_clone(job_v));
    int stopped = jyt_json_bool_field(status, "stopped");
    jyt_value_release(status);
    if (stopped) {
      jyt_value_release(receipt);
      jyt_runtime_error("stream Job stopped while applying backpressure");
      return jyt_llvm_nil_value();
    }
    if (deadline && jyt_now_ns() >= deadline) {
      return jyt_llvm_box_value(receipt);
    }
    jyt_value_release(receipt);
    unsigned long jid = jyt_named_job_id(jyt_value_clone(job_v));
    JytJobSlot *slot = jyt_named_job_find(jid);
    if (slot) {
      jyt_worker_before_blocking();
      struct timespec ts;
      jyt_named_job_retry_timespec(200000ULL, &ts);
      pthread_mutex_lock(&slot->mutex);
      pthread_cond_timedwait(&slot->cond, &slot->mutex, &ts);
      pthread_mutex_unlock(&slot->mutex);
    } else {
      sched_yield();
    }
  }
}

JytValue *jyt_llvm_jobs_collect_unordered_value(JytValue *job_box, JytValue *receipts_box, long timeout_ms) {
  JytValue job_v = job_box ? *job_box : jyt_nil();
  if (!receipts_box || receipts_box->kind != JYT_ARRAY || !receipts_box->as.array_value) {
    return jyt_llvm_box_value(jyt_json_empty_array());
  }
  JytJsonArray *in_r = receipts_box->as.array_value;
  size_t n = in_r->count;
  JytJsonArray *out_arr = jyt_json_array_new();
  if (n == 0) return jyt_llvm_box_value(jyt_json_array_value_take(out_arr));

  unsigned char *done = (unsigned char *)calloc(n, 1);
  size_t remaining = n;
  unsigned long long deadline = timeout_ms > 0 ? jyt_now_ns() + (unsigned long long)timeout_ms * 1000000ULL : 0ULL;
  unsigned long jid = jyt_named_job_id(jyt_value_clone(job_v));
  JytJobSlot *slot = jyt_named_job_find(jid);

  while (remaining > 0) {
    size_t progressed = 0;
    for (size_t i = 0; i < n; i++) {
      if (done[i]) continue;
      JytValue rcpt = jyt_json_array_clone_elem(in_r, i);
      JytValue outcome = jyt_jobs_named_result_builtin(jyt_value_clone(job_v), rcpt, jyt_int(0));
      int ok = jyt_json_bool_field(outcome, "ok");
      if (ok) {
        JytJsonObject *item = jyt_json_object_new();
        jyt_json_object_set_take(item, "index", jyt_int((long)i));
        jyt_json_object_set_take(item, "outcome", outcome);
        jyt_json_array_append_take(out_arr, jyt_json_value_take(item));
        done[i] = 1;
        remaining--;
        progressed++;
      } else {
        JytValue err_v = jyt_json_get_key_borrowed(&outcome, "error");
        int is_timeout = err_v.kind == JYT_STRING && jyt_string_value_compare_cstr(&err_v, "timeout") == 0;
        if (!is_timeout) {
          char *err_s = err_v.kind == JYT_STRING ? jyt_value_to_owned_cstr(err_v) : jyt_strdup("job stage failed");
          jyt_value_release(err_v);
          jyt_value_release(outcome);
          free(done);
          jyt_json_array_release(out_arr);
          jyt_runtime_error(err_s);
          free(err_s);
          return jyt_llvm_nil_value();
        }
        jyt_value_release(err_v);
        jyt_value_release(outcome);
      }
    }
    if (remaining == 0) break;
    if (deadline && jyt_now_ns() >= deadline) {
      free(done);
      jyt_json_array_release(out_arr);
      jyt_runtime_error("timeout");
      return jyt_llvm_nil_value();
    }
    if (progressed == 0 && slot) {
      jyt_worker_before_blocking();
      struct timespec ts;
      jyt_named_job_retry_timespec(500000ULL, &ts);
      pthread_mutex_lock(&slot->mutex);
      pthread_cond_timedwait(&slot->cond, &slot->mutex, &ts);
      pthread_mutex_unlock(&slot->mutex);
    }
  }
  free(done);
  return jyt_llvm_box_value(jyt_json_array_value_take(out_arr));
}

/* ---- v614a D5: Horizontal Cluster Jobs PAL Bridge ---- */

static JytValue jyt_jobs_cluster_call(const char *op, JytValue job_desc, JytValue arg1, JytValue arg2) {
  pthread_mutex_lock(&jyt_jobs_cluster_mutex);
  if (!atomic_load_explicit(&jyt_jobs_cluster_active, memory_order_relaxed) ||
      jyt_jobs_cluster_hook_fn.kind != JYT_CALLABLE) {
    pthread_mutex_unlock(&jyt_jobs_cluster_mutex);
    jyt_value_release(job_desc);
    jyt_value_release(arg1);
    jyt_value_release(arg2);
    return jyt_nil();
  }
  JytValue fn_copy = jyt_value_clone(jyt_jobs_cluster_hook_fn);
  pthread_mutex_unlock(&jyt_jobs_cluster_mutex);

  JytRegionSuspend saved_region = jyt_region_suspend_begin();
  JytValue *argv[4] = {
    jyt_llvm_box_value(jyt_string(op)),
    jyt_llvm_box_value(job_desc),
    jyt_llvm_box_value(arg1),
    jyt_llvm_box_value(arg2)
  };
  jyt_jobs_cluster_bypass++;
  JytValue *ret = jyt_rt_callable_invoke_owned_argv(&fn_copy, argv, 4);
  jyt_jobs_cluster_bypass--;
  jyt_region_suspend_end(saved_region);
  jyt_value_release(fn_copy);
  return jyt_runtime_take_boxed_value(ret, jyt_nil());
}

long jyt_llvm_jobs_cluster_register_i64(JytValue *hook_fn) {
  pthread_mutex_lock(&jyt_jobs_cluster_mutex);
  jyt_value_release(jyt_jobs_cluster_hook_fn);
  jyt_jobs_cluster_hook_fn = jyt_nil();
  if (hook_fn && hook_fn->kind == JYT_CALLABLE) {
    JytValue c = jyt_value_copy_isolated(*hook_fn);
    jyt_value_prepare_global_share(&c);
    jyt_jobs_cluster_hook_fn = c;
    atomic_store_explicit(&jyt_jobs_cluster_active, 1, memory_order_release);
  } else {
    atomic_store_explicit(&jyt_jobs_cluster_active, 0, memory_order_release);
  }
  pthread_mutex_unlock(&jyt_jobs_cluster_mutex);
  return 1;
}

JytValue *jyt_llvm_jobs_local_names_value(void) {
  JytJsonArray *arr = jyt_json_array_new();
  pthread_mutex_lock(&jyt_named_jobs_mutex);
  for (JytJobSlot *job = jyt_named_jobs; job; job = job->next) {
    if (!__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) && !job->creating && job->name) {
      JytJsonObject *info = jyt_json_object_new();
      jyt_json_object_set_take(info, "name", jyt_string(job->name));
      jyt_json_object_set_take(info, "retries", jyt_int(job->max_retries));
      jyt_json_object_set_take(info, "backoff_ms", jyt_int(job->backoff_ms));
      jyt_json_object_set_take(info, "max_backoff_ms", jyt_int(job->max_backoff_ms));
      jyt_json_array_append_take(arr, jyt_json_value_take(info));
    }
  }
  pthread_mutex_unlock(&jyt_named_jobs_mutex);
  return jyt_llvm_box_value(jyt_json_array_value_take(arr));
}

JytValue *jyt_llvm_jobs_exec_local_value(JytValue *job_name, JytValue *payload) {
  if (!job_name || job_name->kind != JYT_STRING) {
    return jyt_llvm_box_value(jyt_result_error_cstr("no_handler", "job name must be a string"));
  }
  JytLlvmWorkerFn fn = NULL;
  pthread_mutex_lock(&jyt_named_jobs_mutex);
  for (JytJobSlot *job = jyt_named_jobs; job; job = job->next) {
    if (!__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) && !job->creating &&
        job->name && jyt_string_value_compare_cstr(job_name, job->name) == 0) {
      fn = job->worker_llvm_fn;
      break;
    }
  }
  pthread_mutex_unlock(&jyt_named_jobs_mutex);
  if (!fn) {
    return jyt_llvm_box_value(jyt_result_error_cstr("no_handler", "job handler not registered on this node"));
  }

  JytValue *volatile arg_box = NULL;
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  jyt_runtime_error_silence_push();
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_error_silence_pop();
    jyt_runtime_recovery_pop(&recovery, 1);
    if (arg_box) jyt_llvm_release_value_ptr(arg_box);
    char *reason = jyt_runtime_failure_reason();
    JytValue err = jyt_result_error_cstr("worker_failed", reason ? reason : "worker_failed");
    free(reason);
    return jyt_llvm_box_value(err);
  }
  JytValue cloned_pay = payload ? jyt_value_copy_isolated(*payload) : jyt_nil();
  arg_box = jyt_llvm_box_value(cloned_pay);
  JytValue *res_box = fn(arg_box);
  jyt_llvm_release_value_ptr(arg_box);
  arg_box = NULL;
  JytValue raw = jyt_runtime_take_boxed_value(res_box, jyt_nil());
  jyt_runtime_error_silence_pop();
  jyt_runtime_recovery_pop(&recovery, 0);
  if (jyt_object_kind_is(raw, "result")) {
    return jyt_llvm_box_value(raw);
  }
  return jyt_llvm_box_value(jyt_result_ok_take(raw));
}

