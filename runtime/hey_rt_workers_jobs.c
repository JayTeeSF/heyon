// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"


static pthread_mutex_t hey_stateless_worker_pools_mutex = PTHREAD_MUTEX_INITIALIZER;
static HeyStatelessWorkerPool *hey_stateless_worker_pools = NULL;
static unsigned long hey_next_stateless_worker_pool_id = 1;
static pthread_mutex_t hey_stateless_worker_scaler_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hey_stateless_worker_scaler_cond = PTHREAD_COND_INITIALIZER;
static pthread_t hey_stateless_worker_scaler_thread;
static int hey_stateless_worker_scaler_started = 0;
static int hey_stateless_worker_scaler_stopping = 0;

typedef struct HeyNamedJobCompletion HeyNamedJobCompletion;

typedef struct HeyJobFallbackReceipt {
  unsigned long id;
  int done;
  int accepted;
  int failed;
  char *error;
  HeyValue value;
  struct HeyJobFallbackReceipt *next;
} HeyJobFallbackReceipt;

typedef struct HeyJobActiveAttempt {
  unsigned long receipt_id;
  void *deadline;
  int cancel_armed;
  struct HeyJobActiveAttempt *next;
} HeyJobActiveAttempt;

typedef struct HeyJobSlot {
  unsigned long id;
  char *name;
  char *worker_name;
  HeyLlvmWorkerFn worker_llvm_fn;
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
  HeyValue pool;
  HeyValue state;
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
  HeyJobFallbackReceipt *fallback_head;
  HeyJobActiveAttempt *active_attempts;
  char *partition_name;
  HeyWorkerContextFn partition_context_fn;
  void *partition_context;
  HeyWorkerContextFreeFn partition_context_free;
  HeyLlvmWorkerFn partition_llvm_fn;
  long partition_count;
  pthread_mutex_t *partition_mutexes;
  unsigned long long *partition_enqueued;
  unsigned long long partition_waits;
  unsigned long long partition_wait_max_ns;
  struct HeyJobSlot *next;
} HeyJobSlot;

struct HeyNamedJobCompletion {
  HeyJobSlot *job;
  unsigned long receipt_id;
  long attempt;
  long partition_index;
  HeyValue payload;
};

static void hey_named_job_complete(HeyValue result, void *context);

static unsigned long long hey_jobs_cancel_grace_ns(void) {
  const char *env = getenv("HEY_JOBS_CANCEL_GRACE_MS");
  if (!env || !*env) return 5000ULL * 1000000ULL;
  char *end = NULL;
  long ms = strtol(env, &end, 10);
  if (end == env || ms < 0) return 5000ULL * 1000000ULL;
  return (unsigned long long)ms * 1000000ULL;
}

static void hey_job_active_unlink(HeyJobSlot *job, HeyJobActiveAttempt *active) {
  if (!job || !active) return;
  pthread_mutex_lock(&job->mutex);
  HeyJobActiveAttempt **link = &job->active_attempts;
  while (*link && *link != active) link = &(*link)->next;
  if (*link == active) *link = active->next;
  active->next = NULL;
  pthread_mutex_unlock(&job->mutex);
}

typedef struct {
  HeyJobSlot *job;
  HeyWorkerContextFn context_fn;
  void *context;
  HeyWorkerContextFreeFn context_free;
  HeyLlvmWorkerFn llvm_fn;
} HeyPartitionWorkerContext;

typedef struct HeyNamedJobRetry {
  HeyNamedJobCompletion *completion;
  unsigned long long due_ns;
  struct HeyNamedJobRetry *next;
} HeyNamedJobRetry;

static pthread_mutex_t hey_named_job_retry_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hey_named_job_retry_cond = PTHREAD_COND_INITIALIZER;
static pthread_t hey_named_job_retry_thread;
static HeyNamedJobRetry *hey_named_job_retries = NULL;
static int hey_named_job_retry_started = 0;
static int hey_named_job_retry_stopping = 0;

static pthread_mutex_t hey_named_jobs_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hey_named_jobs_cond = PTHREAD_COND_INITIALIZER;
static HeyJobSlot *hey_named_jobs = NULL;
static unsigned long hey_next_named_job_id = 1;

static pthread_mutex_t hey_jobs_pal_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int hey_jobs_pal_ready = 0;
static HeyValue hey_jobs_pal_step_fn = {.kind = HEY_NIL};
static HeyJobsPalStepFn hey_jobs_pal_invoker = NULL;

static pthread_mutex_t hey_jobs_cluster_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int hey_jobs_cluster_active = 0;
static HeyValue hey_jobs_cluster_hook_fn = {.kind = HEY_NIL};
static _Thread_local int hey_jobs_cluster_bypass = 0;

static HeyValue hey_jobs_cluster_call(const char *op, HeyValue job_desc, HeyValue arg1, HeyValue arg2);

HEY_RT_INTERNAL unsigned long long hey_now_ns(void);

static pthread_mutex_t hey_jobs_test_clock_mutex = PTHREAD_MUTEX_INITIALIZER;
static int hey_jobs_test_clock_enabled = 0;
static unsigned long long hey_jobs_test_clock_ns = 0;

static unsigned long long hey_jobs_now_ns(void) {
  pthread_mutex_lock(&hey_jobs_test_clock_mutex);
  int enabled = hey_jobs_test_clock_enabled;
  unsigned long long now = hey_jobs_test_clock_ns;
  pthread_mutex_unlock(&hey_jobs_test_clock_mutex);
  return enabled ? now : hey_now_ns();
}

static int hey_jobs_test_clock_active(void) {
  pthread_mutex_lock(&hey_jobs_test_clock_mutex);
  int enabled = hey_jobs_test_clock_enabled;
  pthread_mutex_unlock(&hey_jobs_test_clock_mutex);
  return enabled;
}


static HeyStatelessWorkerPool *hey_stateless_worker_pool_find(unsigned long id) {
  HeyStatelessWorkerPool *found = NULL;
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  for (HeyStatelessWorkerPool *pool = hey_stateless_worker_pools; pool; pool = pool->next) {
    if (pool->id == id) { found = pool; break; }
  }
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
  return found;
}

static unsigned long hey_stateless_worker_pool_id(HeyValue descriptor) {
  if (descriptor.kind != HEY_JSON) {
    hey_runtime_error("workers operation expects a worker pool");
    hey_value_release(descriptor);
    return 0;
  }
  HeyValue id = hey_json_get_key(descriptor, "id");
  if (id.kind != HEY_INT || id.as.int_value <= 0) {
    hey_runtime_error("invalid worker pool descriptor");
    hey_value_release(id);
    return 0;
  }
  unsigned long out = (unsigned long)id.as.int_value;
  hey_value_release(id);
  return out;
}

static long hey_stateless_worker_step(HeyValue *wake);

static unsigned long long hey_workers_now_ns(void) {
  return hey_jobs_test_clock_active() ? hey_jobs_now_ns() : hey_now_ns();
}

static HeyValue hey_stateless_worker_descriptor(HeyStatelessWorkerPool *pool) {
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "kind", hey_string("worker_pool"));
  hey_json_object_set_take(object, "id", hey_int((long)pool->id));
  hey_json_object_set_take(object, "name", hey_string(pool->name ? pool->name : "worker"));
  hey_json_object_set_take(object, "workers", hey_int(pool->worker_count));
  hey_json_object_set_take(object, "capacity", hey_int(pool->capacity));
  hey_json_object_set_take(object, "adaptive", hey_bool(pool->adaptive));
  return hey_json_value_take(object);
}

static void hey_stateless_worker_mark_idle_locked(HeyStatelessWorkerPool *pool, long index) {
  if (!pool || index < 0 || index >= pool->max_workers || !pool->live[index]) return;
  if (!pool->idle[index]) {
    pool->idle[index] = 1;
    pool->idle_count++;
  }
}

static long hey_stateless_worker_take_idle_locked(HeyStatelessWorkerPool *pool) {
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

static long hey_stateless_worker_spawn_locked(HeyStatelessWorkerPool *pool) {
  if (!pool || pool->closed || pool->worker_count >= pool->max_workers) return -1;
  long index = -1;
  for (long i = 0; i < pool->max_workers; i++) {
    if (!pool->live[i]) { index = i; break; }
  }
  if (index < 0) return -1;
  char actor_name[256];
  snprintf(actor_name, sizeof(actor_name), "%s#%llu", pool->name, pool->workers_started + 1ULL);
  HeyValue args[2] = { hey_int((long)pool->id), hey_int(index) };
  pool->actors[index] = hey_actor_spawn_record_owned(actor_name, hey_stateless_worker_step, 0, 2, args);
  if (pool->system_hidden) hey_actor_mark_system_hidden(pool->actors[index]);
  pool->live[index] = 1;
  pool->idle[index] = 1;
  pool->idle_count++;
  pool->worker_count++;
  pool->workers_started++;
  if (pool->worker_count > pool->peak_workers) pool->peak_workers = pool->worker_count;
  return index;
}

static HeyValue hey_stateless_worker_retire_one_locked(HeyStatelessWorkerPool *pool) {
  if (!pool || pool->worker_count <= pool->min_workers) return hey_nil();
  for (long i = pool->max_workers - 1; i >= 0; i--) {
    if (pool->live[i] && pool->idle[i]) {
      HeyValue actor = pool->actors[i];
      pool->actors[i] = hey_nil();
      pool->live[i] = 0;
      pool->idle[i] = 0;
      if (pool->idle_count > 0) pool->idle_count--;
      pool->worker_count--;
      pool->workers_retired++;
      return actor;
    }
  }
  return hey_nil();
}

static unsigned long long hey_stateless_worker_oldest_wait_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || !pool->head) return 0;
  return now >= pool->head->enqueued_ns ? now - pool->head->enqueued_ns : 0;
}

/* A judgement needs a window long enough to hold several items. */
#define HEY_SCALE_WINDOW_MIN_NS 10000000ULL
#define HEY_SCALE_WINDOW_MIN_COMPLETIONS 8ULL
/* Adding a worker must raise throughput by at least 5% to count as helping (.NET hill climbing keeps a change only if it pays). */
#define HEY_SCALE_CLIMB_GAIN 1.05
#define HEY_SCALE_CLIMB_HOLD_NS 500000000ULL

/* The climb test: the scale-up did not pay when throughput after it is under the gain over throughput before it. */
static int hey_scale_climb_stalled(double throughput_per_s, double climb_from_throughput) {
  return throughput_per_s < climb_from_throughput * HEY_SCALE_CLIMB_GAIN;
}

/* Closes the measuring window when it is long enough: the arrival and completion rates feed Little's law, and the
 * completion rate after a scale-up decides whether that scale-up helped. */
static void hey_stateless_worker_window_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool->window_start_set || now < pool->window_start_ns) {
    pool->window_start_ns = now;
    pool->window_start_set = 1;
    pool->window_enqueued = pool->enqueued;
    pool->window_completed = pool->completed;
    return;
  }
  unsigned long long span = now - pool->window_start_ns;
  unsigned long long minimum = pool->scale_interval_ns > HEY_SCALE_WINDOW_MIN_NS ? pool->scale_interval_ns : HEY_SCALE_WINDOW_MIN_NS;
  if (span < minimum) return;
  unsigned long long arrived = pool->enqueued - pool->window_enqueued;
  unsigned long long done = pool->completed - pool->window_completed;
  double prev_tp = pool->throughput_per_s;
  pool->arrival_per_s = (double)arrived * 1e9 / (double)span;
  pool->throughput_per_s = (double)done * 1e9 / (double)span;
  pool->last_window_span_ns = span;
  pool->last_window_completed = done;
  if (done > 0 && (prev_tp <= 0.0 || !hey_scale_climb_stalled(pool->throughput_per_s, prev_tp))) {
    pool->throughput_improved = 1;
  } else {
    pool->throughput_improved = 0;
  }
  if (pool->climb_from_workers > 0 && done >= HEY_SCALE_WINDOW_MIN_COMPLETIONS) {
    if (hey_scale_climb_stalled(pool->throughput_per_s, pool->climb_from_throughput)) {
      pool->climb_ceiling = pool->worker_count;
      pool->climb_hold_until_ns = now + HEY_SCALE_CLIMB_HOLD_NS;
    }
    pool->climb_from_workers = 0;
  }
  if (pool->climb_ceiling > 0 && now >= pool->climb_hold_until_ns) pool->climb_ceiling = 0;
  pool->window_start_ns = now;
  pool->window_enqueued = pool->enqueued;
  pool->window_completed = pool->completed;
}

static void hey_stateless_worker_codel_update_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || !pool->adaptive) return;
  if (!pool->head || pool->latency_target_ns == 0) {
    pool->codel_breach_set = 0;
    pool->codel_breach_since_ns = 0;
    return;
  }
  unsigned long long oldest = hey_stateless_worker_oldest_wait_locked(pool, now);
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

static void hey_stateless_worker_demand_clear_locked(HeyStatelessWorkerPool *pool) {
  pool->demand_head = 0;
  pool->demand_count = 0;
}

static void hey_stateless_worker_demand_expire_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || pool->demand_count == 0) return;
  long newest_idx = (pool->demand_head + pool->demand_count - 1) % HEY_SCALE_DEMAND_RING_CAP;
  if (now < pool->demand_ring[newest_idx].ts_ns) {
    hey_stateless_worker_demand_clear_locked(pool);
    return;
  }
  unsigned long long window = pool->scale_down_idle_ns;
  while (pool->demand_count > 0) {
    HeyScaleDemandSample *front = &pool->demand_ring[pool->demand_head];
    if (window == 0 || now < front->ts_ns || now - front->ts_ns >= window) {
      pool->demand_head = (pool->demand_head + 1) % HEY_SCALE_DEMAND_RING_CAP;
      pool->demand_count--;
    } else {
      break;
    }
  }
}

static void hey_stateless_worker_demand_record_locked(HeyStatelessWorkerPool *pool, unsigned long long now, long demand) {
  if (!pool || !pool->adaptive) return;
  if (pool->created_ns_set && now < pool->created_ns) {
    pool->created_ns = now;
    pool->last_scale_up_ns = 0;
    hey_stateless_worker_demand_clear_locked(pool);
  }
  hey_stateless_worker_demand_expire_locked(pool, now);
  if (demand <= 0 || pool->scale_down_idle_ns == 0) return;
  while (pool->demand_count > 0) {
    long back_idx = (pool->demand_head + pool->demand_count - 1) % HEY_SCALE_DEMAND_RING_CAP;
    if (pool->demand_ring[back_idx].demand <= demand) {
      pool->demand_count--;
    } else {
      break;
    }
  }
  if (pool->demand_count == HEY_SCALE_DEMAND_RING_CAP) {
    long back_idx = (pool->demand_head + pool->demand_count - 1) % HEY_SCALE_DEMAND_RING_CAP;
    pool->demand_ring[back_idx].ts_ns = now;
    pool->demand_ring[back_idx].demand = demand;
    return;
  }
  long push_idx = (pool->demand_head + pool->demand_count) % HEY_SCALE_DEMAND_RING_CAP;
  pool->demand_ring[push_idx].ts_ns = now;
  pool->demand_ring[push_idx].demand = demand;
  pool->demand_count++;
}

static long hey_stateless_worker_rolling_peak_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || !pool->adaptive) return 0;
  hey_stateless_worker_demand_expire_locked(pool, now);
  if (pool->demand_count == 0) return 0;
  return pool->demand_ring[pool->demand_head].demand;
}

/* ---- The scaling decision: a plain context in, a decision out ----
 * Everything the decision reads is gathered into HeyScaleContext under the pool lock; the policy is a pure
 * function of that context (no pool, no clock, no global), so it can be tested from a table, logged and
 * replayed. The callers apply the decision. */
typedef struct HeyScaleContext {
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
} HeyScaleContext;

/* Which rule spoke. A decision carries the last one to change the outcome and a bit for each that fired. */
typedef enum HeyScaleReason {
  HEY_SCALE_NO_CHANGE = 0,   /* nothing fired: keep the current size */
  HEY_SCALE_LATENCY_GROWTH,  /* the head item is older than the target, and its age asks for the most growth */
  HEY_SCALE_BACKLOG_GROWTH,  /* the head item is older than the target, and the backlog asks for at least as much */
  HEY_SCALE_LITTLE_BOUND,    /* Little's law asks for more than the growth */
  HEY_SCALE_CLIMB_CEILING,   /* an added worker raised throughput under 5%: stop at that size for a while */
  HEY_SCALE_SHRINK,          /* demand below workers: step toward max(min_workers, rolling_peak_demand) */
  HEY_SCALE_MIN_CLAMP,
  HEY_SCALE_MAX_CLAMP,
  HEY_SCALE_IDLE_HOLD,       /* a worker would retire, but the pool has not been idle/stabilized long enough */
  HEY_SCALE_COOLDOWN_HOLD,   /* a worker would start or retire, but the last scale event is too recent */
  HEY_SCALE_CODEL_HOLD,      /* queue latency is above target, but has not stayed there for codel_interval_ns */
  HEY_SCALE_HOG_HOLD,        /* active workers made zero completions over a full interval: hold instead of piling on */
  HEY_SCALE_CPU_HOLD,        /* active >= host_cpus without throughput gain: CPU saturated */
  HEY_SCALE_REASON_COUNT
} HeyScaleReason;

typedef struct HeyScaleDecision {
  long desired_workers;
  int reason;      /* HeyScaleReason: the last rule that changed the outcome */
  unsigned fired;  /* bit (1 << HeyScaleReason) for every rule that fired */
  int grow;        /* start one worker now */
  int retire;      /* retire one idle worker now */
} HeyScaleDecision;

static void hey_scale_decision_fire(HeyScaleDecision *decision, HeyScaleReason reason) {
  decision->reason = reason;
  decision->fired |= 1u << reason;
}

/* Hand-written CoDel + hog/CPU progress + rolling-max controller. Pure: reads only *context. */
static HeyScaleDecision hey_scale_default_policy(const HeyScaleContext *context) {
  HeyScaleDecision decision = { context->workers, HEY_SCALE_NO_CHANGE, 0, 0, 0 };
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
        hey_scale_decision_fire(&decision, HEY_SCALE_CODEL_HOLD);
      } else {
        long current = context->workers > 0 ? context->workers : 1;
        long latency_pressure = 1 + (long)(oldest / context->latency_target_ns);
        long backlog_pressure = 1 + (context->queued / current);
        long growth = latency_pressure > backlog_pressure ? latency_pressure : backlog_pressure;
        desired = context->workers + growth;
        hey_scale_decision_fire(&decision, latency_pressure > backlog_pressure ? HEY_SCALE_LATENCY_GROWTH : HEY_SCALE_BACKLOG_GROWTH);
        /* Little's law: keeping up needs about arrival rate x service time workers busy at once. */
        if (context->service_ns > 0 && context->arrival_per_s > 0) {
          double needed = context->arrival_per_s * (double)context->service_ns / 1e9;
          long little = (long)needed + (needed > (double)(long)needed ? 1 : 0);
          if (little > desired) {
            desired = little;
            hey_scale_decision_fire(&decision, HEY_SCALE_LITTLE_BOUND);
          }
        }
        if (context->climb_ceiling > 0 && desired > context->climb_ceiling) {
          desired = context->climb_ceiling;
          hey_scale_decision_fire(&decision, HEY_SCALE_CLIMB_CEILING);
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
          hey_scale_decision_fire(&decision, hog_stalled ? HEY_SCALE_HOG_HOLD : HEY_SCALE_CPU_HOLD);
        }
      }
    }
  } else if (context->active == 0) {
    long target = context->min_workers;
    if (context->rolling_peak_demand > target) target = context->rolling_peak_demand;
    if (target < desired) {
      desired = target;
      hey_scale_decision_fire(&decision, HEY_SCALE_SHRINK);
    }
  } else if (context->rolling_window_ready) {
    long target = context->min_workers;
    long peak = context->rolling_peak_demand > context->active ? context->rolling_peak_demand : context->active;
    if (peak > target) target = peak;
    if (target < desired) {
      desired = target;
      hey_scale_decision_fire(&decision, HEY_SCALE_SHRINK);
    }
  }
  if (desired < context->min_workers) {
    desired = context->min_workers;
    hey_scale_decision_fire(&decision, HEY_SCALE_MIN_CLAMP);
  } else if (desired > context->workers && desired == context->min_workers && !decision.fired) {
    /* Idle below the minimum: the floor is what asks for the worker. */
    hey_scale_decision_fire(&decision, HEY_SCALE_MIN_CLAMP);
  }
  if (desired > context->max_workers) {
    desired = context->max_workers;
    hey_scale_decision_fire(&decision, HEY_SCALE_MAX_CLAMP);
  }
  decision.desired_workers = desired;

  /* One scale event per interval, in either direction. */
  int cooled = context->last_scale_ns == 0 ||
               (context->now_ns >= context->last_scale_ns && context->now_ns - context->last_scale_ns >= context->scale_interval_ns);
  if (desired > context->workers) {
    if (cooled) decision.grow = 1;
    else hey_scale_decision_fire(&decision, HEY_SCALE_COOLDOWN_HOLD);
  }
  /* Scale-down: retire one idle worker when queued == 0 and workers > desired, respecting stabilization/idle + cooldown. */
  if (context->queued == 0 && context->workers > context->min_workers) {
    if (context->active == 0) {
      if (context->workers <= desired) {
        hey_scale_decision_fire(&decision, HEY_SCALE_IDLE_HOLD);
      } else if (!context->idle_since_set || context->now_ns < context->idle_since_ns ||
                 context->now_ns - context->idle_since_ns < context->scale_down_idle_ns) {
        if (context->rolling_window_ready && context->rolling_peak_demand > 0) {
          if (!cooled) {
            if (!decision.grow) hey_scale_decision_fire(&decision, HEY_SCALE_COOLDOWN_HOLD);
          } else {
            decision.retire = 1;
          }
        } else {
          hey_scale_decision_fire(&decision, HEY_SCALE_IDLE_HOLD);
        }
      } else if (!cooled) {
        if (!decision.grow) hey_scale_decision_fire(&decision, HEY_SCALE_COOLDOWN_HOLD);
      } else {
        decision.retire = 1;
      }
    } else if (context->rolling_window_ready && context->workers > desired) {
      if (!cooled) {
        if (!decision.grow) hey_scale_decision_fire(&decision, HEY_SCALE_COOLDOWN_HOLD);
      } else {
        decision.retire = 1;
      }
    }
  }
  return decision;
}

static const char *hey_scale_reason_name(int reason) {
  switch (reason) {
    case HEY_SCALE_NO_CHANGE: return "none";
    case HEY_SCALE_LATENCY_GROWTH: return "queue_latency";
    case HEY_SCALE_BACKLOG_GROWTH: return "backlog";
    case HEY_SCALE_LITTLE_BOUND: return "littles_law";
    case HEY_SCALE_CLIMB_CEILING: return "throughput_ceiling";
    case HEY_SCALE_SHRINK: return "idle";
    case HEY_SCALE_MIN_CLAMP: return "min_workers";
    case HEY_SCALE_MAX_CLAMP: return "max_workers";
    case HEY_SCALE_IDLE_HOLD: return "idle_hold";
    case HEY_SCALE_COOLDOWN_HOLD: return "cooldown";
    case HEY_SCALE_CODEL_HOLD: return "codel_hold";
    case HEY_SCALE_HOG_HOLD: return "hog_hold";
    case HEY_SCALE_CPU_HOLD: return "cpu_hold";
    default: return "unknown";
  }
}

/* ---- The decision ring: opt-in, one per pool, fixed size, written under the pool lock ----
 * One record per decision. An evaluation that reaches the newest record's decision at the same pool size is
 * counted on that record instead of taking a slot, so the ring holds what changed rather than every enqueue.
 * A full ring overwrites its oldest record. Nothing here allocates: the ring is created when it is enabled. */
typedef struct HeyScaleDecisionRecord {
  HeyScaleContext context;        /* the first evaluation's inputs, enough to replay the decision */
  HeyScaleDecision decision;
  unsigned long long sequence;    /* 1 for the pool's first record; a gap at the front means records were overwritten */
  unsigned long long repeats;     /* later evaluations counted on this record */
  unsigned long long last_now_ns; /* the clock of the latest of them */
} HeyScaleDecisionRecord;

typedef struct HeyScaleDecisionLog {
  long capacity;
  long count;                /* records held, at most capacity */
  long next;                 /* the slot the next record takes */
  unsigned long long total;  /* records ever written */
  HeyScaleDecisionRecord records[];
} HeyScaleDecisionLog;

static void hey_scale_decision_log_record_locked(HeyScaleDecisionLog *log, const HeyScaleContext *context, const HeyScaleDecision *decision) {
  if (log->count > 0) {
    HeyScaleDecisionRecord *newest = &log->records[(log->next + log->capacity - 1) % log->capacity];
    if (newest->context.workers == context->workers && newest->decision.desired_workers == decision->desired_workers &&
        newest->decision.reason == decision->reason && newest->decision.fired == decision->fired &&
        newest->decision.grow == decision->grow && newest->decision.retire == decision->retire) {
      newest->repeats++;
      newest->last_now_ns = context->now_ns;
      return;
    }
  }
  HeyScaleDecisionRecord *record = &log->records[log->next];
  record->context = *context;
  record->decision = *decision;
  record->sequence = ++log->total;
  record->repeats = 0;
  record->last_now_ns = context->now_ns;
  log->next = (log->next + 1) % log->capacity;
  if (log->count < log->capacity) log->count++;
}

/* Turns the ring on for one pool. The only allocation the log ever makes. A pool keeps its first ring. */
static void hey_stateless_worker_decision_log_enable(HeyStatelessWorkerPool *pool, long capacity) {
  if (!pool || capacity <= 0) return;
  size_t bytes = sizeof(HeyScaleDecisionLog) + sizeof(HeyScaleDecisionRecord) * (size_t)capacity;
  HeyScaleDecisionLog *log = (HeyScaleDecisionLog *)hey_xmalloc(bytes);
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
static HeyValue hey_scale_decision_log_value_locked(const HeyScaleDecisionLog *log) {
  HeyJsonArray *array = hey_json_array_new();
  long first = (log->next + log->capacity - log->count) % log->capacity;
  for (long i = 0; i < log->count; i++) {
    const HeyScaleDecisionRecord *record = &log->records[(first + i) % log->capacity];
    const HeyScaleContext *context = &record->context;
    HeyJsonObject *item = hey_json_object_new();
    hey_json_object_set_take(item, "sequence", hey_int((long)record->sequence));
    hey_json_object_set_take(item, "clock_ns", hey_int((long)context->now_ns));
    hey_json_object_set_take(item, "workers", hey_int(context->workers));
    hey_json_object_set_take(item, "min_workers", hey_int(context->min_workers));
    hey_json_object_set_take(item, "max_workers", hey_int(context->max_workers));
    hey_json_object_set_take(item, "queued", hey_int(context->queued));
    hey_json_object_set_take(item, "active", hey_int(context->active));
    hey_json_object_set_take(item, "waiting", hey_bool(context->has_waiting));
    hey_json_object_set_take(item, "queue_latency_ns", hey_int((long)context->oldest_wait_ns));
    hey_json_object_set_take(item, "latency_target_ns", hey_int((long)context->latency_target_ns));
    hey_json_object_set_take(item, "service_ns", hey_int((long)context->service_ns));
    hey_json_object_set_take(item, "arrival_per_s", hey_float(context->arrival_per_s));
    hey_json_object_set_take(item, "throughput_per_s", hey_float(context->throughput_per_s));
    hey_json_object_set_take(item, "scaling_ceiling", hey_int(context->climb_ceiling));
    hey_json_object_set_take(item, "scale_interval_ns", hey_int((long)context->scale_interval_ns));
    hey_json_object_set_take(item, "last_scale_ns", hey_int((long)context->last_scale_ns));
    hey_json_object_set_take(item, "scale_down_idle_ns", hey_int((long)context->scale_down_idle_ns));
    hey_json_object_set_take(item, "idle_since_ns", hey_int((long)context->idle_since_ns));
    hey_json_object_set_take(item, "idle_since_set", hey_bool(context->idle_since_set));
    hey_json_object_set_take(item, "desired_workers", hey_int(record->decision.desired_workers));
    hey_json_object_set_take(item, "reason", hey_string(hey_scale_reason_name(record->decision.reason)));
    HeyJsonArray *fired = hey_json_array_new();
    for (int reason = HEY_SCALE_NO_CHANGE + 1; reason < HEY_SCALE_REASON_COUNT; reason++) {
      if (record->decision.fired & (1u << reason)) hey_json_array_append_take(fired, hey_string(hey_scale_reason_name(reason)));
    }
    hey_json_object_set_take(item, "fired", hey_json_array_value_take(fired));
    hey_json_object_set_take(item, "grow", hey_bool(record->decision.grow));
    hey_json_object_set_take(item, "retire", hey_bool(record->decision.retire));
    hey_json_object_set_take(item, "repeats", hey_int((long)record->repeats));
    hey_json_object_set_take(item, "last_clock_ns", hey_int((long)record->last_now_ns));
    hey_json_array_append_take(array, hey_json_value_take(item));
  }
  return hey_json_array_value_take(array);
}

/* Every input the policy reads, taken from the pool under its lock. Reads only. */
static void hey_scale_context_locked(HeyStatelessWorkerPool *pool, unsigned long long now, HeyScaleContext *context) {
  memset(context, 0, sizeof(*context));
  context->now_ns = now;
  context->workers = pool->worker_count;
  context->min_workers = pool->min_workers;
  context->max_workers = pool->max_workers;
  context->queued = pool->queued;
  context->active = pool->active;
  context->has_waiting = pool->head != NULL;
  context->oldest_wait_ns = hey_stateless_worker_oldest_wait_locked(pool, now);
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
  context->rolling_peak_demand = hey_stateless_worker_rolling_peak_locked(pool, now);
  unsigned long long ref_ns = pool->last_scale_up_ns > pool->created_ns ? pool->last_scale_up_ns : pool->created_ns;
  context->rolling_window_ready = (pool->created_ns_set || pool->last_scale_up_ns > 0) &&
                                  pool->scale_down_idle_ns > 0 &&
                                  now >= ref_ns && (now - ref_ns) >= pool->scale_down_idle_ns;
}

static HeyScaleDecision hey_stateless_worker_update_desired_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  HeyScaleDecision decision = { 0, HEY_SCALE_NO_CHANGE, 0, 0, 0 };
  if (!pool) return decision;
  if (!pool->adaptive) {
    pool->desired_workers = pool->worker_count;
    decision.desired_workers = pool->worker_count;
    return decision;
  }
  hey_stateless_worker_window_locked(pool, now);
  hey_stateless_worker_codel_update_locked(pool, now);
  hey_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
  HeyScaleContext context;
  hey_scale_context_locked(pool, now, &context);
  decision = hey_scale_default_policy(&context);
  pool->desired_workers = decision.desired_workers;
  if (pool->decision_log) hey_scale_decision_log_record_locked(pool->decision_log, &context, &decision);
  return decision;
}

static long hey_stateless_worker_maybe_scale_up_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  HeyScaleDecision decision = hey_stateless_worker_update_desired_locked(pool, now);
  if (!pool || !pool->adaptive || !decision.grow) return -1;
  long before = pool->worker_count;
  long index = hey_stateless_worker_spawn_locked(pool);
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
    hey_stateless_worker_demand_record_locked(pool, now, pool->worker_count);
  }
  return index;
}

static HeyValue hey_stateless_worker_maybe_scale_down_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  HeyScaleDecision decision = hey_stateless_worker_update_desired_locked(pool, now);
  if (!pool || !pool->adaptive || pool->queued != 0 || pool->worker_count <= pool->min_workers) return hey_nil();
  if (pool->active == 0 && !pool->idle_since_set) {
    pool->idle_since_ns = now;
    pool->idle_since_set = 1;
    return hey_nil();
  }
  if (!decision.retire) return hey_nil();
  HeyValue actor = hey_stateless_worker_retire_one_locked(pool);
  if (actor.kind != HEY_NIL) {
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

static void hey_stateless_worker_scaler_signal(void) {
  pthread_mutex_lock(&hey_stateless_worker_scaler_mutex);
  pthread_cond_broadcast(&hey_stateless_worker_scaler_cond);
  pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
}

static void hey_stateless_worker_scaler_timespec(unsigned long long delay_ns, struct timespec *deadline) {
  clock_gettime(CLOCK_REALTIME, deadline);
  deadline->tv_sec += (time_t)(delay_ns / 1000000000ULL);
  deadline->tv_nsec += (long)(delay_ns % 1000000000ULL);
  if (deadline->tv_nsec >= 1000000000L) {
    deadline->tv_sec += deadline->tv_nsec / 1000000000L;
    deadline->tv_nsec %= 1000000000L;
  }
}

static void hey_stateless_worker_scaler_tick(void) {
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  HeyStatelessWorkerPool *pool = hey_stateless_worker_pools;
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
  while (pool) {
    HeyValue wake_actor = hey_nil();
    HeyValue retired_actor = hey_nil();
    pthread_mutex_lock(&pool->mutex);
    if (pool->adaptive && !pool->closed) {
      unsigned long long now = hey_workers_now_ns();
      long wake_index = hey_stateless_worker_maybe_scale_up_locked(pool, now);
      if (wake_index >= 0) wake_actor = hey_value_clone(pool->actors[wake_index]);
      retired_actor = hey_stateless_worker_maybe_scale_down_locked(pool, now);
    }
    pthread_mutex_unlock(&pool->mutex);
    if (wake_actor.kind != HEY_NIL) hey_actor_send_move_value(wake_actor, hey_bool(1));
    if (retired_actor.kind != HEY_NIL) hey_actor_stop_value(retired_actor);
    pool = pool->next;
  }
}

static void *hey_stateless_worker_scaler_main(void *unused) {
  (void)unused;
  pthread_mutex_lock(&hey_stateless_worker_scaler_mutex);
  while (!hey_stateless_worker_scaler_stopping) {
    if (hey_jobs_test_clock_active()) {
      pthread_cond_wait(&hey_stateless_worker_scaler_cond, &hey_stateless_worker_scaler_mutex);
    } else {
      struct timespec deadline;
      hey_stateless_worker_scaler_timespec(10000000ULL, &deadline);
      pthread_cond_timedwait(&hey_stateless_worker_scaler_cond, &hey_stateless_worker_scaler_mutex, &deadline);
    }
    if (hey_stateless_worker_scaler_stopping) break;
    pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
    hey_stateless_worker_scaler_tick();
    pthread_mutex_lock(&hey_stateless_worker_scaler_mutex);
  }
  pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
  return NULL;
}

static int hey_stateless_worker_scaler_start(void) {
  pthread_mutex_lock(&hey_stateless_worker_scaler_mutex);
  if (!hey_stateless_worker_scaler_started) {
    hey_stateless_worker_scaler_stopping = 0;
    if (pthread_create(&hey_stateless_worker_scaler_thread, NULL, hey_stateless_worker_scaler_main, NULL) != 0) {
      pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
      return 0;
    }
    hey_stateless_worker_scaler_started = 1;
  }
  pthread_cond_broadcast(&hey_stateless_worker_scaler_cond);
  pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
  return 1;
}

HEY_RT_INTERNAL void hey_stateless_worker_scaler_shutdown(void) {
  pthread_mutex_lock(&hey_stateless_worker_scaler_mutex);
  if (!hey_stateless_worker_scaler_started) {
    hey_stateless_worker_scaler_stopping = 1;
    pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
    return;
  }
  hey_stateless_worker_scaler_stopping = 1;
  pthread_cond_broadcast(&hey_stateless_worker_scaler_cond);
  pthread_mutex_unlock(&hey_stateless_worker_scaler_mutex);
  pthread_join(hey_stateless_worker_scaler_thread, NULL);
  hey_stateless_worker_scaler_started = 0;
}

/* One pool task as its own unit of work. Kept out of the worker loop for the setjmp rule. */
static HeyValue hey_worker_task_run_contained(HeyStatelessWorkerPool *pool, HeyWorkerTask *task, int *out_failed) {
  if (out_failed) *out_failed = 0;
  HeyValue *volatile boxed = NULL;
  void *volatile deadline = NULL;
  HeyJobSlot *volatile active_job = NULL;
  HeyJobActiveAttempt active_attempt;
  memset(&active_attempt, 0, sizeof(active_attempt));
  HeyRuntimeRecovery recovery;
  hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    if (out_failed) *out_failed = 1;
    if (boxed) { hey_llvm_release_value_ptr(boxed); boxed = NULL; }
    hey_runtime_recovery_pop(&recovery, 1);
    if (active_job) { hey_job_active_unlink(active_job, &active_attempt); active_job = NULL; }
    hey_unit_deadline_end(deadline);
    if (hey_unit_failed_reason == HEY_UNIT_REASON_TIMEOUT) {
      hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
      return hey_result_error_cstr("timeout", "timeout");
    }
    if (hey_unit_failed_reason == HEY_UNIT_REASON_CANCELLED) {
      hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
      return hey_result_error_cstr("cancelled", "cancelled");
    }
    if (hey_runtime_error_silence_depth == 0) {
      fprintf(stderr, "hey: worker task stopped by a runtime error; failing this attempt\n");
      fflush(stderr);
    }
    /* The attempt's error is the failure reason, "<kind>: <message>", with the kind as its code. */
    char *reason = hey_runtime_failure_reason();
    HeyValue failed = hey_result_error_cstr(hey_failure_kind_name(hey_runtime_last_failure_kind()), reason);
    free(reason);
    return failed;
  }
  HeyValue execution_result = hey_nil();
  void *task_region = hey_region_push_turn();
  if (task->completion == hey_named_job_complete && task->completion_context) {
    HeyNamedJobCompletion *comp = (HeyNamedJobCompletion *)task->completion_context;
    deadline = hey_unit_deadline_begin_cancelable(pool->attempt_timeout_ns);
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
        hey_unit_deadline_arm_cancel_after(deadline, hey_jobs_cancel_grace_ns(), HEY_UNIT_REASON_CANCELLED);
      }
      pthread_mutex_unlock(&comp->job->mutex);
    }
  } else if (pool->attempt_timeout_ns) {
    deadline = hey_unit_deadline_begin(pool->attempt_timeout_ns);
  }
  if (pool->llvm_fn) {
    boxed = hey_llvm_box_value(task->message);
    task->message = hey_nil();
    HeyValue *result = pool->llvm_fn(boxed);
    hey_llvm_release_value_ptr(boxed);
    boxed = NULL;
    if (result) {
      execution_result = task->completion ? hey_region_promote_value(*result) : hey_nil();
      hey_llvm_release_value_ptr(result);
    }
  } else if (pool->context_fn) {
    HeyValue message = task->message;
    task->message = hey_nil();
    HeyValue raw_res = pool->context_fn(message, pool->context);
    if (task->completion) {
      execution_result = hey_region_promote_value(raw_res);
    }
    hey_value_release(raw_res);
  } else {
    hey_value_release(task->message);
    task->message = hey_nil();
  }
  if (active_job) { hey_job_active_unlink(active_job, &active_attempt); active_job = NULL; }
  hey_unit_deadline_end(deadline);
  hey_region_pop_turn(task_region);
  hey_runtime_recovery_pop(&recovery, 0);
  return execution_result;
}

static long hey_stateless_worker_step(HeyValue *wake) {
  hey_llvm_release_value_ptr(wake);
  HeyActor *self = hey_current_actor;
  HeyValue pool_id_value = hey_current_actor_arg_clone(0);
  HeyValue index_value = hey_current_actor_arg_clone(1);
  unsigned long pool_id = pool_id_value.kind == HEY_INT && pool_id_value.as.int_value > 0 ? (unsigned long)pool_id_value.as.int_value : 0;
  long index = index_value.kind == HEY_INT ? index_value.as.int_value : -1;
  hey_value_release(pool_id_value);
  hey_value_release(index_value);
  HeyStatelessWorkerPool *pool = hey_stateless_worker_pool_find(pool_id);
  if (!pool) return 1;

  HeyWorkerTask *task = NULL;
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
    unsigned long long now = hey_workers_now_ns();
    hey_stateless_worker_codel_update_locked(pool, now);
    hey_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
    unsigned long long queue_wait_ns = now >= task->enqueued_ns ? now - task->enqueued_ns : 0;
    pool->queue_wait_total_ns += queue_wait_ns;
    if (queue_wait_ns > pool->queue_wait_max_ns) pool->queue_wait_max_ns = queue_wait_ns;
  } else {
    hey_stateless_worker_mark_idle_locked(pool, index);
  }
  pthread_mutex_unlock(&pool->mutex);
  if (!task) return 1;

  unsigned long long service_started = hey_now_ns();
  int task_failed = 0;
  HeyValue execution_result = hey_worker_task_run_contained(pool, task, &task_failed);
  unsigned long long service_took = hey_now_ns() - service_started;
  if (task->completion) task->completion(execution_result, task->completion_context);
  else hey_value_release(execution_result);
  free(task);

  int continue_work = 0;
  long scale_wake_index = -1;
  HeyValue scale_wake_actor = hey_nil();
  pthread_mutex_lock(&pool->mutex);
  if (pool->active > 0) pool->active--;
  if (task_failed) {
    pool->failed++;
  } else {
    pool->completed++;
    if (pool->last_window_completed == 0) pool->last_window_completed = 1;
  }
  pool->service_ns = pool->service_ns == 0 ? service_took : (pool->service_ns * 7ULL + service_took) / 8ULL;
  unsigned long long done_now = hey_workers_now_ns();
  hey_stateless_worker_demand_record_locked(pool, done_now, pool->active + pool->queued);
  if (!pool->closed && pool->head) {
    continue_work = 1;
    scale_wake_index = hey_stateless_worker_maybe_scale_up_locked(pool, done_now);
    if (scale_wake_index >= 0) scale_wake_actor = hey_value_clone(pool->actors[scale_wake_index]);
  } else {
    hey_stateless_worker_codel_update_locked(pool, done_now);
    hey_stateless_worker_mark_idle_locked(pool, index);
    if (pool->active == 0 && pool->queued == 0 && !pool->idle_since_set) {
      pool->idle_since_ns = done_now;
      pool->idle_since_set = 1;
    }
  }
  pthread_mutex_unlock(&pool->mutex);
  if (scale_wake_actor.kind != HEY_NIL) hey_actor_send_move_value(scale_wake_actor, hey_bool(1));
  if (pool->adaptive) hey_stateless_worker_scaler_signal();
  if (continue_work) {
    HeyValue me = hey_actor_value(self);
    hey_actor_send_move_value(me, hey_bool(1));
    hey_value_release(me);
  }
  return 1;
}

/* count is a fixed size; the scaling bounds and target describe a pool that sizes itself. Mixing them is refused. */
static int hey_pool_size_check(const char *constructor, long count, long min_workers, long max_workers, long latency_target_ns,
                               long scale_interval_ms, long scale_down_idle_ms) {
  char message[256];
  if (count > 0 && (min_workers > 0 || max_workers > 0 || latency_target_ns > 0 || scale_interval_ms > 0 || scale_down_idle_ms > 0)) {
    snprintf(message, sizeof(message), "%s count is a fixed size and cannot be combined with min_workers, max_workers, latency_target_ns, scale_interval_ms or scale_down_idle_ms", constructor);
    hey_runtime_error(message);
    return 0;
  }
  if (min_workers > 0 && max_workers > 0 && max_workers < min_workers) {
    snprintf(message, sizeof(message), "%s max_workers must be at least min_workers, got %ld and %ld", constructor, max_workers, min_workers);
    hey_runtime_error(message);
    return 0;
  }
  return 1;
}

/* cost_index names the calibrated cost of one item of this kind; the automatic latency target is 100 times it (design 7c). */
static HeyValue hey_workers_create_common(const char *name, HeyWorkerContextFn context_fn, void *context, HeyWorkerContextFreeFn context_free, HeyLlvmWorkerFn llvm_fn,
                                          long count, long min_workers, long max_workers, long latency_target_ns, long capacity, int cost_index,
                                          long scale_interval_ms, long scale_down_idle_ms) {
  int adaptive = count <= 0;
  int automatic_target = latency_target_ns <= 0;
  if (adaptive) {
    if (min_workers <= 0) min_workers = 1;
    if (max_workers <= 0) max_workers = (long)hey_default_worker_count();
    if (max_workers < min_workers) max_workers = min_workers;
    if (automatic_target) latency_target_ns = 100L * hey_cost_ns(cost_index);
    count = min_workers;
  } else {
    min_workers = count;
    max_workers = count;
    latency_target_ns = 0;
  }
  if (capacity <= 0) capacity = max_workers * 64;
  if (capacity < max_workers) capacity = max_workers;

  HeyStatelessWorkerPool *pool = (HeyStatelessWorkerPool *)hey_xmalloc(sizeof(HeyStatelessWorkerPool));
  memset(pool, 0, sizeof(*pool));
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  pool->id = hey_next_stateless_worker_pool_id++;
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
  pool->name = hey_strdup(name ? name : "worker");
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
  pool->host_cpus = (long)hey_default_worker_count();
  pool->created_ns = hey_workers_now_ns();
  pool->created_ns_set = 1;
  pool->actors = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * (size_t)max_workers);
  pool->live = (unsigned char *)calloc((size_t)max_workers, 1);
  pool->idle = (unsigned char *)calloc((size_t)max_workers, 1);
  if (!pool->live || !pool->idle) abort();
  for (long i = 0; i < max_workers; i++) pool->actors[i] = hey_nil();
  for (long i = 0; i < count; i++) hey_stateless_worker_spawn_locked(pool);
  pool->desired_workers = pool->worker_count;
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  pool->next = hey_stateless_worker_pools;
  hey_stateless_worker_pools = pool;
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
  if (pool->adaptive && !hey_stateless_worker_scaler_start()) {
    hey_runtime_error("could not start adaptive worker scaler");
  }
  return hey_stateless_worker_descriptor(pool);
}


static int hey_descriptor_kind_is(HeyValue descriptor, const char *expected) {
  if (descriptor.kind != HEY_JSON) return 0;
  HeyValue kind = hey_json_get_key_borrowed(&descriptor, "kind");
  int matches = kind.kind == HEY_STRING && hey_string_value_compare_cstr(&kind, expected) == 0;
  hey_value_release(kind);
  return matches;
}

HEY_RT_INTERNAL HeyValue hey_workers_enqueue_internal(HeyValue descriptor, HeyValue message,
                                             HeyWorkerTaskCompletionFn completion,
                                             HeyWorkerTaskCancelFn cancel,
                                             void *completion_context) {
  hey_outbox_flush();
  unsigned long id = hey_stateless_worker_pool_id(descriptor);
  HeyStatelessWorkerPool *pool = hey_stateless_worker_pool_find(id);
  if (!pool) { hey_value_release(message); return hey_bool(0); }

  HeyWorkerTask *task = NULL;
  long wake_index = -1;
  long scale_wake_index = -1;
  HeyValue wake_actor = hey_nil();
  HeyValue scale_wake_actor = hey_nil();
  pthread_mutex_lock(&pool->mutex);
  if (pool->closed || pool->queued >= pool->capacity) {
    pool->rejected++;
  } else {
    unsigned long long now = hey_workers_now_ns();
    int waking_from_idle = pool->idle_since_set || (pool->active == 0 && pool->queued == 0);
    task = (HeyWorkerTask *)hey_xmalloc(sizeof(HeyWorkerTask));
    /* I5 (b): thread handoff -- this message is read by a pool worker. See hey_actor_enqueue_take. */
    task->message = hey_value_isolate_owned(message);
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
    hey_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
    scale_wake_index = hey_stateless_worker_maybe_scale_up_locked(pool, now);
    wake_index = hey_stateless_worker_take_idle_locked(pool);
    if (wake_index >= 0) wake_actor = hey_value_clone(pool->actors[wake_index]);
    if (scale_wake_index >= 0 && scale_wake_index != wake_index) scale_wake_actor = hey_value_clone(pool->actors[scale_wake_index]);
  }
  pthread_mutex_unlock(&pool->mutex);

  if (!task) {
    hey_value_release(message);
    return hey_bool(0);
  }
  if (wake_actor.kind != HEY_NIL) hey_actor_send_move_value(wake_actor, hey_bool(1));
  if (scale_wake_actor.kind != HEY_NIL) hey_actor_send_move_value(scale_wake_actor, hey_bool(1));
  if (pool->adaptive) hey_stateless_worker_scaler_signal();
  return hey_bool(1);
}

HeyValue hey_workers_enqueue_builtin(HeyValue descriptor, HeyValue message) {
  if (hey_descriptor_kind_is(descriptor, "job") || descriptor.kind == HEY_STRING) {
    return hey_jobs_named_enqueue_builtin(descriptor, message);
  }
  return hey_workers_enqueue_internal(descriptor, message, NULL, NULL, NULL);
}

HeyValue hey_workers_status_builtin(HeyValue descriptor) {
  if (hey_descriptor_kind_is(descriptor, "job")) return hey_jobs_named_status_builtin(descriptor);
  unsigned long id = hey_stateless_worker_pool_id(descriptor);
  HeyStatelessWorkerPool *pool = hey_stateless_worker_pool_find(id);
  if (!pool) return hey_nil();
  HeyJsonObject *out = hey_json_object_new();
  long scale_wake_index = -1;
  HeyValue scale_wake_actor = hey_nil();
  HeyValue retired_actor = hey_nil();
  pthread_mutex_lock(&pool->mutex);
  unsigned long long now = hey_workers_now_ns();
  scale_wake_index = hey_stateless_worker_maybe_scale_up_locked(pool, now);
  if (scale_wake_index >= 0) scale_wake_actor = hey_value_clone(pool->actors[scale_wake_index]);
  retired_actor = hey_stateless_worker_maybe_scale_down_locked(pool, now);
  unsigned long long oldest_wait_ns = hey_stateless_worker_oldest_wait_locked(pool, now);
  const char *last_scale_reason = pool->last_scale_direction > 0 ? "queue_latency" : (pool->last_scale_direction < 0 ? "idle" : "none");
  hey_json_object_set_take(out, "kind", hey_string("worker_pool_status"));
  hey_json_object_set_take(out, "name", hey_string(pool->name));
  hey_json_object_set_take(out, "workers", hey_int(pool->worker_count));
  hey_json_object_set_take(out, "current_workers", hey_int(pool->worker_count));
  hey_json_object_set_take(out, "desired_workers", hey_int(pool->desired_workers));
  hey_json_object_set_take(out, "min_workers", hey_int(pool->min_workers));
  hey_json_object_set_take(out, "max_workers", hey_int(pool->max_workers));
  hey_json_object_set_take(out, "peak_workers", hey_int(pool->peak_workers));
  hey_json_object_set_take(out, "adaptive", hey_bool(pool->adaptive));
  hey_json_object_set_take(out, "latency_target_ns", hey_int((long)pool->latency_target_ns));
  hey_json_object_set_take(out, "latency_target", hey_string(!pool->adaptive ? "none" : (pool->latency_target_automatic ? "automatic" : "set")));
  hey_json_object_set_take(out, "scale_interval_ns", hey_int((long)pool->scale_interval_ns));
  hey_json_object_set_take(out, "scale_down_idle_ns", hey_int((long)pool->scale_down_idle_ns));
  hey_json_object_set_take(out, "service_ns", hey_int((long)pool->service_ns));
  hey_json_object_set_take(out, "arrival_per_s", hey_int((long)pool->arrival_per_s));
  hey_json_object_set_take(out, "throughput_per_s", hey_int((long)pool->throughput_per_s));
  hey_json_object_set_take(out, "scaling_ceiling", hey_int(pool->climb_ceiling));
  hey_json_object_set_take(out, "scale_up_events", hey_int((long)pool->scale_up_events));
  hey_json_object_set_take(out, "scale_down_events", hey_int((long)pool->scale_down_events));
  hey_json_object_set_take(out, "workers_started", hey_int((long)pool->workers_started));
  hey_json_object_set_take(out, "workers_retired", hey_int((long)pool->workers_retired));
  hey_json_object_set_take(out, "last_scale_reason", hey_string(last_scale_reason));
  hey_json_object_set_take(out, "capacity", hey_int(pool->capacity));
  hey_json_object_set_take(out, "queued", hey_int(pool->queued));
  hey_json_object_set_take(out, "active", hey_int(pool->active));
  hey_json_object_set_take(out, "idle", hey_int(pool->idle_count));
  hey_json_object_set_take(out, "enqueued", hey_int((long)pool->enqueued));
  hey_json_object_set_take(out, "started", hey_int((long)pool->started));
  hey_json_object_set_take(out, "completed", hey_int((long)pool->completed));
  hey_json_object_set_take(out, "failed", hey_int((long)pool->failed));
  hey_json_object_set_take(out, "rejected", hey_int((long)pool->rejected));
  hey_json_object_set_take(out, "queue_latency_ns", hey_int((long)oldest_wait_ns));
  hey_json_object_set_take(out, "queue_wait_avg_ns", hey_int(pool->started > 0 ? (long)(pool->queue_wait_total_ns / pool->started) : 0));
  hey_json_object_set_take(out, "queue_wait_max_ns", hey_int((long)pool->queue_wait_max_ns));
  hey_json_object_set_take(out, "closed", hey_bool(pool->closed));
  /* Added only for a pool that keeps the ring, so every other pool's status is what it was. */
  if (pool->decision_log) hey_json_object_set_take(out, "scale_decisions", hey_scale_decision_log_value_locked(pool->decision_log));
  pthread_mutex_unlock(&pool->mutex);
  if (scale_wake_actor.kind != HEY_NIL) hey_actor_send_move_value(scale_wake_actor, hey_bool(1));
  if (retired_actor.kind != HEY_NIL) hey_actor_stop_value(retired_actor);
  return hey_json_value_take(out);
}

HeyValue hey_workers_stop_builtin(HeyValue descriptor) {
  if (hey_descriptor_kind_is(descriptor, "job")) return hey_jobs_named_stop_builtin(descriptor);
  unsigned long id = hey_stateless_worker_pool_id(descriptor);
  HeyStatelessWorkerPool *pool = hey_stateless_worker_pool_find(id);
  if (!pool) return hey_bool(0);
  HeyValue *actors = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * (size_t)pool->max_workers);
  long actor_count = 0;
  pthread_mutex_lock(&pool->mutex);
  pool->closed = 1;
  HeyWorkerTask *task = pool->head;
  pool->head = NULL;
  pool->tail = NULL;
  pool->queued = 0;
  for (long i = 0; i < pool->max_workers; i++) {
    if (pool->live[i]) {
      actors[actor_count++] = pool->actors[i];
      pool->actors[i] = hey_nil();
      pool->live[i] = 0;
      pool->idle[i] = 0;
    }
  }
  pool->worker_count = 0;
  pool->desired_workers = 0;
  pool->idle_count = 0;
  pthread_mutex_unlock(&pool->mutex);
  while (task) {
    HeyWorkerTask *next = task->next;
    hey_value_release(task->message);
    if (task->cancel) task->cancel(task->completion_context);
    free(task);
    task = next;
  }
  for (long i = 0; i < actor_count; i++) hey_actor_stop_value(actors[i]);
  free(actors);
  if (pool->adaptive) hey_stateless_worker_scaler_signal();
  return hey_bool(1);
}

HeyValue *hey_llvm_workers_enqueue_value(HeyValue *pool, HeyValue *message) {
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(message);  /* falsification-site jobs-workers-enqueue-payload -- the site `Job.enqueue(x)` actually reaches on the self-hosted lane */
  return hey_llvm_box_value(hey_workers_enqueue_builtin(pool ? hey_value_clone(*pool) : hey_nil(), message ? hey_value_clone(*message) : hey_nil()));
}
HeyValue *hey_llvm_workers_status_value(HeyValue *pool) {
  return hey_llvm_box_value(hey_workers_status_builtin(pool ? hey_value_clone(*pool) : hey_nil()));
}
HeyValue *hey_llvm_workers_stop_value(HeyValue *pool) {
  return hey_llvm_box_value(hey_workers_stop_builtin(pool ? hey_value_clone(*pool) : hey_nil()));
}

int hey_jobs_pal_is_registered(void) {
  return atomic_load_explicit(&hey_jobs_pal_ready, memory_order_acquire);
}

HeyValue hey_jobs_pal_register_with_invoker(HeyValue step_fn, HeyJobsPalStepFn invoker) {
  if (atomic_load_explicit(&hey_jobs_pal_ready, memory_order_acquire)) return hey_bool(1);
  pthread_mutex_lock(&hey_jobs_pal_mutex);
  if (!atomic_load_explicit(&hey_jobs_pal_ready, memory_order_relaxed)) {
    hey_value_release(hey_jobs_pal_step_fn);
    hey_jobs_pal_step_fn = hey_value_copy_isolated(step_fn);
    hey_jobs_pal_invoker = invoker;
    atomic_store_explicit(&hey_jobs_pal_ready, 1, memory_order_release);
  }
  pthread_mutex_unlock(&hey_jobs_pal_mutex);
  return hey_bool(1);
}

static HeyValue hey_jobs_pal_compiled_invoker(HeyValue step_fn, HeyValue *op, HeyValue *state, HeyValue *arg) {
  if (step_fn.kind != HEY_CALLABLE || !step_fn.as.callable_value || !step_fn.as.callable_value->entry)
    return hey_nil();
  HeyValue *argv[] = {
    hey_llvm_box_value(op ? *op : hey_nil()),
    hey_llvm_box_value(state ? *state : hey_nil()),
    hey_llvm_box_value(arg ? *arg : hey_nil()),
  };
  if (op) *op = hey_nil();
  if (state) *state = hey_nil();
  if (arg) *arg = hey_nil();
  HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&step_fn, argv, 3);
  return hey_runtime_take_boxed_value(boxed, hey_nil());
}

HeyValue *hey_llvm_jobs_pal_register_value(HeyValue *step_fn) {
  return hey_llvm_box_value(hey_jobs_pal_register_with_invoker(step_fn ? *step_fn : hey_nil(), hey_jobs_pal_compiled_invoker));
}

static HeyValue hey_jobs_pal_step_locked(HeyJobSlot *slot, const char *op, HeyValue arg) {
  HeyValue op_val = hey_string(op);
  HeyValue cur_state = slot->state;
  slot->state = hey_nil();
  HeyRegionSuspend saved_region = hey_region_suspend_begin();
  hey_turn.no_park++;
  HeyValue res = hey_jobs_pal_invoker ? hey_jobs_pal_invoker(hey_jobs_pal_step_fn, &op_val, &cur_state, &arg) : hey_nil();
  hey_turn.no_park--;
  hey_region_suspend_end(saved_region);
  hey_value_release(op_val);
  hey_value_release(cur_state);
  hey_value_release(arg);
  if (res.kind == HEY_JSON) {
    HeyValue state = hey_json_get_key_borrowed(&res, "state");
    if (res.as.json_value && hey_rc_object_is_unique(res.as.json_value)) {
      hey_json_object_set_take(res.as.json_value, "state", hey_nil());
    }
    slot->state = hey_value_copy_isolated(state);
    hey_value_release(state);
    HeyValue notify = hey_json_get_key_borrowed(&res, "notify");
    int should_notify = notify.kind == HEY_BOOL && notify.as.bool_value;
    hey_value_release(notify);
    if (should_notify) pthread_cond_broadcast(&slot->cond);
  }
  return res;
}

static HeyValue hey_jobs_pal_take_out_isolated(HeyValue res) {
  if (res.kind != HEY_JSON) {
    hey_value_release(res);
    return hey_nil();
  }
  HeyValue out = hey_json_get_key_borrowed(&res, "out");
  HeyValue isolated = hey_value_copy_isolated(out);
  hey_value_release(out);
  hey_value_release(res);
  return isolated;
}

static HeyJobSlot *hey_named_job_find(unsigned long id) {
  HeyJobSlot *found = NULL;
  pthread_mutex_lock(&hey_named_jobs_mutex);
  for (HeyJobSlot *job = hey_named_jobs; job; job = job->next) {
    if (job->id == id) { found = job; break; }
  }
  pthread_mutex_unlock(&hey_named_jobs_mutex);
  return found;
}

HEY_RT_INTERNAL void hey_jobs_mark_system_hidden(HeyValue job_desc) {
  if (job_desc.kind != HEY_JSON || !job_desc.as.json_value) return;
  HeyValue *jid = hey_json_find_value_range(job_desc.as.json_value, "id", 2);
  if (!jid || jid->kind != HEY_INT || jid->as.int_value <= 0) return;
  HeyJobSlot *job = hey_named_job_find((unsigned long)jid->as.int_value);
  if (!job) return;
  pthread_mutex_lock(&job->mutex);
  HeyValue pool_desc = job->pool;
  HeyValue *pid = (pool_desc.kind == HEY_JSON && pool_desc.as.json_value)
    ? hey_json_find_value_range(pool_desc.as.json_value, "id", 2) : NULL;
  unsigned long pool_id = (pid && pid->kind == HEY_INT && pid->as.int_value > 0) ? (unsigned long)pid->as.int_value : 0;
  pthread_mutex_unlock(&job->mutex);
  HeyStatelessWorkerPool *pool = pool_id ? hey_stateless_worker_pool_find(pool_id) : NULL;
  if (!pool) return;
  pthread_mutex_lock(&pool->mutex);
  pool->system_hidden = 1;
  for (long i = 0; i < pool->max_workers; i++) {
    if (pool->live[i]) hey_actor_mark_system_hidden(pool->actors[i]);
  }
  pthread_mutex_unlock(&pool->mutex);
}

static unsigned long hey_named_job_id(HeyValue descriptor) {
  if (descriptor.kind != HEY_JSON) {
    hey_runtime_error("Jobs operation expects a Job descriptor");
    hey_value_release(descriptor);
    return 0;
  }
  HeyValue id = hey_json_get_key(descriptor, "id");
  if (id.kind != HEY_INT || id.as.int_value <= 0) {
    hey_runtime_error("invalid Job descriptor");
    hey_value_release(id);
    return 0;
  }
  unsigned long out = (unsigned long)id.as.int_value;
  hey_value_release(id);
  return out;
}

static HeyValue hey_named_job_descriptor(HeyJobSlot *job) {
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "kind", hey_string("job"));
  hey_json_object_set_take(object, "id", hey_int((long)job->id));
  hey_json_object_set_take(object, "name", hey_string(job->name));
  hey_json_object_set_take(object, "worker", hey_string(job->worker_name));
  hey_json_object_set_take(object, "retries", hey_int(job->max_retries));
  hey_json_object_set_take(object, "backoff_ms", hey_int(job->backoff_ms));
  hey_json_object_set_take(object, "max_backoff_ms", hey_int(job->max_backoff_ms));
  hey_json_object_set_take(object, "durable", hey_bool(job->journal_path && *job->journal_path));
  if (job->journal_path) hey_json_object_set_take(object, "journal_path", hey_string(job->journal_path));
  return hey_json_value_take(object);
}

static long hey_json_long_field(HeyValue object, const char *key, long fallback) {
  HeyValue value = hey_json_get_key_borrowed(&object, key);
  long out = value.kind == HEY_INT ? value.as.int_value : fallback;
  hey_value_release(value);
  return out;
}

static int hey_json_bool_field(HeyValue object, const char *key) {
  HeyValue value = hey_json_get_key_borrowed(&object, key);
  int out = value.kind == HEY_BOOL && value.as.bool_value;
  hey_value_release(value);
  return out;
}

static void hey_named_job_cancel_completion(HeyNamedJobCompletion *completion) {
  if (!completion) return;
  hey_value_release(completion->payload);
  free(completion);
}

static void hey_named_job_complete(HeyValue result, void *context);
static void hey_named_job_cancel(void *context);

static HeyValue hey_partition_call(HeyWorkerContextFn context_fn, void *context,
                                   HeyLlvmWorkerFn llvm_fn, HeyValue message) {
  if (llvm_fn) {
    HeyValue *boxed = hey_llvm_box_value(message);
    HeyValue *result = llvm_fn(boxed);
    hey_llvm_release_value_ptr(boxed);
    if (!result) return hey_nil();
    HeyValue out = hey_value_clone(*result);
    hey_llvm_release_value_ptr(result);
    return out;
  }
  if (context_fn) return context_fn(message, context);
  
  hey_value_release(message);
  return hey_nil();
}

static unsigned long long hey_partition_hash_bytes(const unsigned char *data, size_t len) {
  unsigned long long hash = 1469598103934665603ULL;
  for (size_t i = 0; i < len; i++) {
    hash ^= (unsigned long long)data[i];
    hash *= 1099511628211ULL;
  }
  return hash;
}

static long hey_named_job_partition_index(HeyJobSlot *job, HeyValue payload) {
  if (!job || job->partition_count <= 0) return -1;
  HeyValue key = hey_partition_call(job->partition_context_fn,
                                    job->partition_context, job->partition_llvm_fn,
                                    hey_value_clone(payload));
  HeyValue canonical = hey_json_stringify_canonical(key);
  HeyTextView text = hey_text_view(&canonical);
  unsigned long long hash = hey_partition_hash_bytes((const unsigned char *)text.data, text.length);
  free(text.owned);
  hey_value_release(canonical);
  return (long)(hash % (unsigned long long)job->partition_count);
}

static HeyValue hey_partition_worker_call(HeyValue message, void *context) {
  HeyPartitionWorkerContext *worker = (HeyPartitionWorkerContext *)context;
  if (!worker || !worker->job) {
    hey_value_release(message);
    return hey_nil();
  }
  HeyValue partition_value = hey_json_get_key_borrowed(&message, "partition");
  HeyValue payload = hey_json_get_key(message, "payload");
  long partition = partition_value.kind == HEY_INT ? partition_value.as.int_value : -1;
  hey_value_release(partition_value);
  HeyJobSlot *job = worker->job;
  if (partition < 0 || partition >= job->partition_count) {
    hey_value_release(payload);
    return hey_nil();
  }
  unsigned long long wait_started = 0;
  int waited = pthread_mutex_trylock(&job->partition_mutexes[partition]) != 0;
  if (waited) {
    wait_started = hey_now_ns();
    pthread_mutex_lock(&job->partition_mutexes[partition]);
  }
  if (waited) {
    unsigned long long waited_ns = hey_now_ns() - wait_started;
    pthread_mutex_lock(&job->mutex);
    job->partition_waits++;
    if (waited_ns > job->partition_wait_max_ns) job->partition_wait_max_ns = waited_ns;
    pthread_mutex_unlock(&job->mutex);
  }
  hey_turn.no_park++;
  HeyValue result = hey_partition_call(worker->context_fn, worker->context,
                                       worker->llvm_fn, payload);
  hey_turn.no_park--;
  pthread_mutex_unlock(&job->partition_mutexes[partition]);
  return result;
}

static void hey_partition_worker_context_free(void *context) {
  HeyPartitionWorkerContext *worker = (HeyPartitionWorkerContext *)context;
  if (!worker) return;
  if (worker->context_free && worker->context) worker->context_free(worker->context);
  free(worker);
}

static int hey_named_job_schedule_attempt(HeyNamedJobCompletion *completion) {
  if (!completion || !completion->job) return 0;
  HeyValue worker_payload = hey_value_clone(completion->payload);
  if (completion->job->partition_count > 0) {
    HeyJsonObject *wrapped = hey_json_object_new();
    hey_json_object_set_take(wrapped, "partition", hey_int(completion->partition_index));
    hey_json_object_set_take(wrapped, "payload", worker_payload);
    worker_payload = hey_json_value_take(wrapped);
  }
  HeyValue accepted_value = hey_workers_enqueue_internal(
    hey_value_clone(completion->job->pool),
    worker_payload,
    hey_named_job_complete,
    hey_named_job_cancel,
    completion
  );
  int accepted = accepted_value.kind == HEY_BOOL && accepted_value.as.bool_value;
  hey_value_release(accepted_value);
  return accepted;
}

static void hey_named_job_finish_failure(HeyNamedJobCompletion *completion, const char *error) {
  HeyJobSlot *job = completion ? completion->job : NULL;
  if (!job) { hey_named_job_cancel_completion(completion); return; }
  pthread_mutex_lock(&job->mutex);
  if (hey_jobs_pal_is_registered() && job->state.kind == HEY_JSON) {
    HeyJsonObject *arg = hey_json_object_new();
    hey_json_object_set_take(arg, "receipt_id", hey_int((long)completion->receipt_id));
    hey_json_object_set_take(arg, "attempt", hey_int(completion->attempt));
    hey_json_object_set_take(arg, "error", hey_string(error ? error : "worker_failed"));
    hey_json_object_set_take(arg, "payload", hey_value_copy_isolated(completion->payload));
    hey_value_release(hey_jobs_pal_step_locked(job, "fail_terminal", hey_json_value_take(arg)));
  } else {
    for (HeyJobFallbackReceipt *rec = job->fallback_head; rec; rec = rec->next) {
      if (rec->id == completion->receipt_id && !rec->done) {
        rec->failed = 1;
        rec->done = 1;
        free(rec->error);
        rec->error = hey_strdup(error ? error : "worker_failed");
        pthread_cond_broadcast(&job->cond);
        break;
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  hey_named_job_cancel_completion(completion);
}

static void hey_named_job_retry_timespec(unsigned long long delay_ns, struct timespec *deadline) {
  clock_gettime(CLOCK_REALTIME, deadline);
  deadline->tv_sec += (time_t)(delay_ns / 1000000000ULL);
  deadline->tv_nsec += (long)(delay_ns % 1000000000ULL);
  if (deadline->tv_nsec >= 1000000000L) {
    deadline->tv_sec += deadline->tv_nsec / 1000000000L;
    deadline->tv_nsec %= 1000000000L;
  }
}

static void *hey_named_job_retry_main(void *unused) {
  (void)unused;
  pthread_mutex_lock(&hey_named_job_retry_mutex);
  while (!hey_named_job_retry_stopping) {
    while (!hey_named_job_retry_stopping && !hey_named_job_retries) {
      pthread_cond_wait(&hey_named_job_retry_cond, &hey_named_job_retry_mutex);
    }
    if (hey_named_job_retry_stopping) break;
    unsigned long long now = hey_jobs_now_ns();
    HeyNamedJobRetry *node = hey_named_job_retries;
    if (node && node->due_ns > now) {
      if (hey_jobs_test_clock_active()) {
        pthread_cond_wait(&hey_named_job_retry_cond, &hey_named_job_retry_mutex);
      } else {
        struct timespec deadline;
        hey_named_job_retry_timespec(node->due_ns - now, &deadline);
        pthread_cond_timedwait(&hey_named_job_retry_cond, &hey_named_job_retry_mutex, &deadline);
      }
      continue;
    }
    if (!node) continue;
    hey_named_job_retries = node->next;
    pthread_mutex_unlock(&hey_named_job_retry_mutex);
    if (!hey_named_job_schedule_attempt(node->completion)) {
      hey_named_job_finish_failure(node->completion, "retry_queue_full");
    }
    free(node);
    pthread_mutex_lock(&hey_named_job_retry_mutex);
  }
  HeyNamedJobRetry *pending = hey_named_job_retries;
  hey_named_job_retries = NULL;
  pthread_mutex_unlock(&hey_named_job_retry_mutex);
  while (pending) {
    HeyNamedJobRetry *next = pending->next;
    hey_named_job_finish_failure(pending->completion, "runtime_shutdown");
    free(pending);
    pending = next;
  }
  return NULL;
}

static int hey_named_job_schedule_retry(HeyNamedJobCompletion *completion, long delay_ms) {
  if (!completion || !completion->job) return 0;
  if (delay_ms <= 0) return hey_named_job_schedule_attempt(completion);
  HeyNamedJobRetry *node = (HeyNamedJobRetry *)hey_xmalloc(sizeof(HeyNamedJobRetry));
  node->completion = completion;
  node->due_ns = hey_jobs_now_ns() + (unsigned long long)delay_ms * 1000000ULL;
  node->next = NULL;
  pthread_mutex_lock(&hey_named_job_retry_mutex);
  if (hey_named_job_retry_stopping) {
    pthread_mutex_unlock(&hey_named_job_retry_mutex);
    free(node);
    return 0;
  }
  if (!hey_named_job_retry_started) {
    hey_named_job_retry_started = 1;
    if (pthread_create(&hey_named_job_retry_thread, NULL, hey_named_job_retry_main, NULL) != 0) {
      hey_named_job_retry_started = 0;
      pthread_mutex_unlock(&hey_named_job_retry_mutex);
      free(node);
      return 0;
    }
  }
  HeyNamedJobRetry **slot = &hey_named_job_retries;
  while (*slot && (*slot)->due_ns <= node->due_ns) slot = &(*slot)->next;
  node->next = *slot;
  *slot = node;
  pthread_cond_broadcast(&hey_named_job_retry_cond);
  pthread_mutex_unlock(&hey_named_job_retry_mutex);
  return 1;
}

static void hey_named_job_complete(HeyValue result, void *context) {
  HeyNamedJobCompletion *completion = (HeyNamedJobCompletion *)context;
  if (!completion || !completion->job) {
    hey_value_release(result);
    hey_named_job_cancel_completion(completion);
    return;
  }
  HeyJobSlot *job = completion->job;
  pthread_mutex_lock(&job->mutex);
  if (hey_jobs_pal_is_registered() && job->state.kind == HEY_JSON) {
    HeyJsonObject *arg = hey_json_object_new();
    HeyValue isolated_result = hey_value_copy_isolated(result);
    hey_value_release(result);
    hey_json_object_set_take(arg, "receipt_id", hey_int((long)completion->receipt_id));
    hey_json_object_set_take(arg, "attempt", hey_int(completion->attempt));
    hey_json_object_set_take(arg, "result", isolated_result);
    hey_json_object_set_take(arg, "payload", hey_value_copy_isolated(completion->payload));
    hey_json_object_set_take(arg, "stopped", hey_bool(__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0));
    HeyValue step = hey_jobs_pal_step_locked(job, "complete", hey_json_value_take(arg));
    HeyValue action_val = step.kind == HEY_JSON ? hey_json_get_key_borrowed(&step, "action") : hey_nil();
    int is_retry = action_val.kind == HEY_STRING && hey_string_value_compare_cstr(&action_val, "retry") == 0;
    hey_value_release(action_val);
    long delay_ms = is_retry ? hey_json_long_field(step, "delay_ms", 0) : 0;
    long next_attempt = is_retry ? hey_json_long_field(step, "next_attempt", completion->attempt + 1) : 0;
    hey_value_release(step);
    pthread_mutex_unlock(&job->mutex);
    if (is_retry) {
      completion->attempt = next_attempt;
      if (hey_named_job_schedule_retry(completion, delay_ms)) return;
      hey_named_job_finish_failure(completion, "retry_queue_full");
      return;
    }
    hey_named_job_cancel_completion(completion);
    return;
  }
  /* Minimal fallback for standalone C harnesses that do not link stdlib/Jobs.hey. */
  int is_err = hey_object_kind_is(result, "result");
  int failed = 0;
  HeyValue ok_value = result;
  char *err_str = NULL;
  if (is_err) {
    HeyValue ok_field = hey_json_get_key_borrowed(&result, "ok");
    int ok_bool = ok_field.kind == HEY_BOOL && ok_field.as.bool_value;
    hey_value_release(ok_field);
    if (ok_bool) {
      ok_value = hey_json_get_key_borrowed(&result, "value");
    } else {
      failed = 1;
      ok_value = hey_nil();
      HeyValue msg = hey_json_get_key_borrowed(&result, "error");
      err_str = msg.kind == HEY_STRING ? hey_value_to_owned_cstr(msg) : hey_strdup("worker_failed");
      hey_value_release(msg);
    }
    hey_value_release(result);
  }
  for (HeyJobFallbackReceipt *rec = job->fallback_head; rec; rec = rec->next) {
    if (rec->id == completion->receipt_id && !rec->done) {
      rec->done = 1;
      rec->failed = failed;
      if (failed) rec->error = err_str;
      else rec->value = hey_value_copy_isolated(ok_value);
      err_str = NULL;
      pthread_cond_broadcast(&job->cond);
      break;
    }
  }
  pthread_mutex_unlock(&job->mutex);
  free(err_str);
  hey_value_release(ok_value);
  hey_named_job_cancel_completion(completion);
}

static void hey_named_job_cancel(void *context) {
  HeyNamedJobCompletion *completion = (HeyNamedJobCompletion *)context;
  if (!completion || !completion->job) { hey_named_job_cancel_completion(completion); return; }
  HeyJobSlot *job = completion->job;
  pthread_mutex_lock(&job->mutex);
  if (hey_jobs_pal_is_registered() && job->state.kind == HEY_JSON) {
    hey_value_release(hey_jobs_pal_step_locked(job, "cancel_task", hey_int((long)completion->receipt_id)));
  } else {
    for (HeyJobFallbackReceipt *rec = job->fallback_head; rec; rec = rec->next) {
      if (rec->id == completion->receipt_id && !rec->done) {
        rec->done = 1;
        rec->failed = 1;
        rec->error = hey_strdup("cancelled");
        pthread_cond_broadcast(&job->cond);
        break;
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  hey_named_job_cancel_completion(completion);
}

static void hey_named_job_cancel_pending_retries(HeyJobSlot *job) {
  HeyNamedJobRetry *removed = NULL;
  pthread_mutex_lock(&hey_named_job_retry_mutex);
  HeyNamedJobRetry **slot = &hey_named_job_retries;
  while (*slot) {
    HeyNamedJobRetry *node = *slot;
    if (node->completion && node->completion->job == job) {
      *slot = node->next;
      node->next = removed;
      removed = node;
    } else {
      slot = &node->next;
    }
  }
  pthread_cond_broadcast(&hey_named_job_retry_cond);
  pthread_mutex_unlock(&hey_named_job_retry_mutex);
  while (removed) {
    HeyNamedJobRetry *next = removed->next;
    hey_named_job_cancel(removed->completion);
    free(removed);
    removed = next;
  }
}

HEY_RT_INTERNAL void hey_named_job_retry_shutdown(void) {
  pthread_mutex_lock(&hey_named_job_retry_mutex);
  if (!hey_named_job_retry_started) {
    hey_named_job_retry_stopping = 1;
    pthread_mutex_unlock(&hey_named_job_retry_mutex);
    return;
  }
  hey_named_job_retry_stopping = 1;
  pthread_cond_broadcast(&hey_named_job_retry_cond);
  pthread_mutex_unlock(&hey_named_job_retry_mutex);
  pthread_join(hey_named_job_retry_thread, NULL);
  hey_named_job_retry_started = 0;
}

static const char *hey_named_job_ensure_mismatch_option(const HeyJobSlot *other,
                                                        long eff_count, long eff_min_workers, long eff_max_workers,
                                                        long eff_latency_target_ns, long eff_capacity,
                                                        long eff_retries, long eff_result_capacity,
                                                        long eff_dead_letter_capacity, long eff_backoff_ms,
                                                        long eff_max_backoff_ms, long eff_idempotency_capacity,
                                                        const char *eff_journal_path, long eff_journal_compact_after,
                                                        const char *eff_partition_name,
                                                        HeyLlvmWorkerFn partition_llvm_fn, long eff_partition_count,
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

static void hey_jobs_pal_init_slot(HeyJobSlot *job) {
  if (!hey_jobs_pal_is_registered()) return;
  HeyJsonObject *cfg = hey_json_object_new();
  hey_json_object_set_take(cfg, "name", hey_string(job->name));
  hey_json_object_set_take(cfg, "worker", hey_string(job->worker_name));
  hey_json_object_set_take(cfg, "retries", hey_int(job->max_retries));
  hey_json_object_set_take(cfg, "result_capacity", hey_int(job->result_capacity));
  hey_json_object_set_take(cfg, "attempt_timeout_ns", hey_int(job->attempt_timeout_ns));
  hey_json_object_set_take(cfg, "dead_letter_capacity", hey_int(job->dead_letter_capacity));
  hey_json_object_set_take(cfg, "backoff_ms", hey_int(job->backoff_ms));
  hey_json_object_set_take(cfg, "max_backoff_ms", hey_int(job->max_backoff_ms));
  hey_json_object_set_take(cfg, "idempotency_capacity", hey_int(job->idempotency_capacity));
  hey_json_object_set_take(cfg, "journal_path", hey_string(job->journal_path ? job->journal_path : ""));
  hey_json_object_set_take(cfg, "journal_compact_after", hey_int(job->journal_compact_after));
  hey_json_object_set_take(cfg, "partition_count", hey_int(job->partition_count));
  hey_json_object_set_take(cfg, "partition_by", hey_string(job->partition_name ? job->partition_name : ""));
  hey_json_object_set_take(cfg, "scale_interval_ms", hey_int(job->cfg_scale_interval_ms));
  hey_json_object_set_take(cfg, "scale_down_idle_ms", hey_int(job->cfg_scale_down_idle_ms));
  pthread_mutex_lock(&job->mutex);
  if (job->state.kind == HEY_JSON) {
    pthread_mutex_unlock(&job->mutex);
    hey_value_release(hey_json_value_take(cfg));
    return;
  }
  HeyValue init_res = hey_jobs_pal_step_locked(job, "init", hey_json_value_take(cfg));
  HeyValue replay_items = init_res.kind == HEY_JSON ? hey_json_get_key_borrowed(&init_res, "replay_items") : hey_nil();
  HeyValue isolated_replay = hey_value_copy_isolated(replay_items);
  hey_value_release(replay_items);
  hey_value_release(init_res);
  pthread_mutex_unlock(&job->mutex);
  if (isolated_replay.kind == HEY_ARRAY && isolated_replay.as.array_value) {
    HeyJsonArray *arr = isolated_replay.as.array_value;
    for (size_t i = 0; i < arr->count; i++) {
      int item_rel = 0;
      HeyValue item = hey_json_array_borrow_elem(arr, i, &item_rel);
      long rid = hey_json_long_field(item, "receipt_id", 0);
      long att = hey_json_long_field(item, "attempt", 1);
      HeyValue payload = hey_json_get_key_borrowed(&item, "payload");
      if (item_rel) hey_value_release(item);
      long p_idx = hey_named_job_partition_index(job, payload);
      HeyNamedJobCompletion *completion = (HeyNamedJobCompletion *)hey_xmalloc(sizeof(HeyNamedJobCompletion));
      completion->job = job;
      completion->receipt_id = (unsigned long)rid;
      completion->attempt = att > 0 ? att : 1;
      completion->partition_index = p_idx;
      completion->payload = hey_value_copy_isolated(payload);
      hey_value_release(payload);
      int accepted = hey_named_job_schedule_attempt(completion);
      if (!accepted) hey_named_job_cancel_completion(completion);
      pthread_mutex_lock(&job->mutex);
      HeyJsonObject *upd = hey_json_object_new();
      hey_json_object_set_take(upd, "receipt_id", hey_int(rid));
      hey_json_object_set_take(upd, "partition", hey_int(p_idx));
      hey_json_object_set_take(upd, "accepted", hey_bool(accepted));
      hey_value_release(hey_jobs_pal_step_locked(job, "replay_update", hey_json_value_take(upd)));
      pthread_mutex_unlock(&job->mutex);
    }
  }
  hey_value_release(isolated_replay);
}

static HeyValue hey_jobs_define_or_ensure_worker_common(const char *name, const char *worker_name,
                                                        HeyWorkerContextFn context_fn,
                                                        void *context, HeyWorkerContextFreeFn context_free,
                                                        HeyLlvmWorkerFn llvm_fn, long count, long min_workers, long max_workers,
                                                        long latency_target_ns, long capacity,
                                                        long retries, long result_capacity, long dead_letter_capacity,
                                                        long backoff_ms, long max_backoff_ms,
                                                        long idempotency_capacity,
                                                        const char *journal_path, long journal_compact_after,
                                                        const char *partition_name,
                                                        HeyWorkerContextFn partition_context_fn, void *partition_context,
                                                        HeyWorkerContextFreeFn partition_context_free,
                                                        HeyLlvmWorkerFn partition_llvm_fn, long partition_count,
                                                        long attempt_timeout_ns, long decision_log_capacity,
                                                        long scale_interval_ms, long scale_down_idle_ms,
                                                        int ensure_if_running) {
  const char *ctor_name = ensure_if_running ? "Jobs.ensure" : "Jobs.define";
  if (count > 0 && (min_workers > 0 || max_workers > 0 || latency_target_ns > 0 || scale_interval_ms > 0 || scale_down_idle_ms > 0)) {
    char message[256];
    snprintf(message, sizeof(message), "%s count is a fixed size and cannot be combined with min_workers, max_workers, latency_target_ns, scale_interval_ms or scale_down_idle_ms", ctor_name);
    if (context_free && context) context_free(context);
    if (partition_context_free && partition_context) partition_context_free(partition_context);
    hey_runtime_error(message);
    return hey_nil();
  }
  if (min_workers > 0 && max_workers > 0 && max_workers < min_workers) {
    char message[256];
    snprintf(message, sizeof(message), "%s max_workers must be at least min_workers, got %ld and %ld", ctor_name, max_workers, min_workers);
    if (context_free && context) context_free(context);
    if (partition_context_free && partition_context) partition_context_free(partition_context);
    hey_runtime_error(message);
    return hey_nil();
  }
  int has_partition_fn = partition_context_fn || partition_llvm_fn;
  if ((has_partition_fn && partition_count <= 0) || (!has_partition_fn && partition_count > 0)) {
    char message[256];
    snprintf(message, sizeof(message), "%s partitioning requires both partition_by and partitions", ctor_name);
    if (context_free && context) context_free(context);
    if (partition_context_free && partition_context) partition_context_free(partition_context);
    hey_runtime_error(message);
    return hey_nil();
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

  pthread_mutex_lock(&hey_named_jobs_mutex);
  for (;;) {
    int waiting = 0;
    for (HeyJobSlot *other = hey_named_jobs; other; other = other->next) {
      if (!__atomic_load_n(&other->stopped, __ATOMIC_ACQUIRE) && strcmp(other->name, wanted) == 0) {
        if (other->creating) {
          waiting = 1;
          pthread_cond_wait(&hey_named_jobs_cond, &hey_named_jobs_mutex);
          break;
        }
        if (!ensure_if_running) {
          char message[512];
          snprintf(message, sizeof(message), "Jobs.define name '%s' is already defined by a running Job; stop it first or choose another name", wanted);
          if (context_free && context) context_free(context);
          if (partition_context_free && partition_context) partition_context_free(partition_context);
          pthread_mutex_unlock(&hey_named_jobs_mutex);
          hey_runtime_error(message);
          return hey_nil();
        }
        int same_worker = strcmp(other->worker_name, eff_worker_name) == 0 &&
                          other->worker_llvm_fn == llvm_fn;
        if (!same_worker) {
          char message[512];
          snprintf(message, sizeof(message), "Jobs.ensure name '%s' is already running with worker '%s' (requested '%s')",
                   wanted, other->worker_name, eff_worker_name);
          if (context_free && context) context_free(context);
          if (partition_context_free && partition_context) partition_context_free(partition_context);
          pthread_mutex_unlock(&hey_named_jobs_mutex);
          hey_runtime_error(message);
          return hey_nil();
        }
        const char *mismatch_opt = hey_named_job_ensure_mismatch_option(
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
          pthread_mutex_unlock(&hey_named_jobs_mutex);
          hey_runtime_error(message);
          return hey_nil();
        }
        HeyValue existing_desc = hey_named_job_descriptor(other);
        if (context_free && context) context_free(context);
        if (partition_context_free && partition_context) partition_context_free(partition_context);
        pthread_mutex_unlock(&hey_named_jobs_mutex);
        return existing_desc;
      }
    }
    if (!waiting) break;
  }

  HeyJobSlot *job = (HeyJobSlot *)hey_xmalloc(sizeof(HeyJobSlot));
  memset(job, 0, sizeof(*job));
  job->name = hey_strdup(wanted);
  job->worker_name = hey_strdup(eff_worker_name);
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
  job->state = hey_nil();
  job->fallback_next_id = 1;
  job->max_retries = eff_retries;
  job->result_capacity = eff_result_capacity;
  job->dead_letter_capacity = eff_dead_letter_capacity;
  job->backoff_ms = eff_backoff_ms;
  job->max_backoff_ms = eff_max_backoff_ms;
  job->idempotency_capacity = eff_idempotency_capacity;
  job->journal_path = eff_journal_path ? hey_strdup(eff_journal_path) : NULL;
  job->journal_compact_after = eff_journal_compact_after;
  job->partition_count = eff_partition_count;
  job->partition_name = eff_partition_name ? hey_strdup(eff_partition_name) : NULL;
  job->partition_context_fn = partition_context_fn;
  job->partition_context = partition_context;
  job->partition_context_free = partition_context_free;
  job->partition_llvm_fn = partition_llvm_fn;
  job->attempt_timeout_ns = eff_attempt_timeout_ns;
  job->id = hey_next_named_job_id++;
  job->next = hey_named_jobs;
  hey_named_jobs = job;
  pthread_mutex_unlock(&hey_named_jobs_mutex);

  if (job->partition_count > 0) {
    job->partition_mutexes = (pthread_mutex_t *)hey_xmalloc(sizeof(pthread_mutex_t) * (size_t)job->partition_count);
    job->partition_enqueued = (unsigned long long *)calloc((size_t)job->partition_count, sizeof(unsigned long long));
    if (!job->partition_enqueued) abort();
    for (long i = 0; i < job->partition_count; i++) pthread_mutex_init(&job->partition_mutexes[i], NULL);
    HeyPartitionWorkerContext *worker = (HeyPartitionWorkerContext *)hey_xmalloc(sizeof(HeyPartitionWorkerContext));
    worker->job = job;
    worker->context_fn = context_fn;
    worker->context = context;
    worker->context_free = context_free;
    worker->llvm_fn = llvm_fn;
    job->pool = hey_workers_create_common(job->worker_name, hey_partition_worker_call, worker,
                                           hey_partition_worker_context_free, NULL, count, min_workers, max_workers,
                                           latency_target_ns, capacity, HEY_COST_JOB_ITEM,
                                           eff_scale_interval_ms, eff_scale_down_idle_ms);
  } else {
    job->pool = hey_workers_create_common(job->worker_name, context_fn, context, context_free, llvm_fn,
                                           count, min_workers, max_workers, latency_target_ns, capacity, HEY_COST_JOB_ITEM,
                                           eff_scale_interval_ms, eff_scale_down_idle_ms);
  }
  if (attempt_timeout_ns > 0 && job->pool.kind == HEY_JSON) {
    HeyStatelessWorkerPool *attempt_pool = hey_stateless_worker_pool_find(hey_stateless_worker_pool_id(hey_value_clone(job->pool)));
    if (attempt_pool) attempt_pool->attempt_timeout_ns = (unsigned long long)attempt_timeout_ns;
  }
  if (decision_log_capacity > 0 && job->pool.kind == HEY_JSON) {
    hey_stateless_worker_decision_log_enable(hey_stateless_worker_pool_find(hey_stateless_worker_pool_id(hey_value_clone(job->pool))), decision_log_capacity);
  }

  hey_jobs_pal_init_slot(job);

  pthread_mutex_lock(&hey_named_jobs_mutex);
  job->creating = 0;
  pthread_cond_broadcast(&hey_named_jobs_cond);
  pthread_mutex_unlock(&hey_named_jobs_mutex);
  return hey_named_job_descriptor(job);
}

static HeyValue hey_jobs_define_worker_common(const char *name, const char *worker_name,
                                               HeyWorkerContextFn context_fn,
                                               void *context, HeyWorkerContextFreeFn context_free,
                                               HeyLlvmWorkerFn llvm_fn, long count, long min_workers, long max_workers,
                                               long latency_target_ns, long capacity,
                                               long retries, long result_capacity, long dead_letter_capacity,
                                               long backoff_ms, long max_backoff_ms,
                                               long idempotency_capacity,
                                               const char *journal_path, long journal_compact_after,
                                               const char *partition_name,
                                               HeyWorkerContextFn partition_context_fn, void *partition_context,
                                               HeyWorkerContextFreeFn partition_context_free,
                                               HeyLlvmWorkerFn partition_llvm_fn, long partition_count,
                                               long attempt_timeout_ns, long decision_log_capacity,
                                               long scale_interval_ms, long scale_down_idle_ms) {
  return hey_jobs_define_or_ensure_worker_common(
      name, worker_name, context_fn, context, context_free, llvm_fn, count, min_workers, max_workers,
      latency_target_ns, capacity, retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms,
      idempotency_capacity, journal_path, journal_compact_after, partition_name,
      partition_context_fn, partition_context, partition_context_free, partition_llvm_fn, partition_count,
      attempt_timeout_ns, decision_log_capacity, scale_interval_ms, scale_down_idle_ms, 0);
}

HeyValue hey_jobs_pal_lookup_borrowed(HeyValue name_value) {
  if (name_value.kind != HEY_STRING || !hey_string_value_length(&name_value)) {
    hey_runtime_error("Jobs.lookup name must be a non-empty string");
    return hey_nil();
  }
  HeyCstrLease lease;
  const char *wanted = hey_cstr_lease_open(&lease, &name_value, "Job name");
  if (!wanted) return hey_nil();
  HeyValue found = hey_nil();
  pthread_mutex_lock(&hey_named_jobs_mutex);
  for (;;) {
    int waiting = 0;
    for (HeyJobSlot *job = hey_named_jobs; job; job = job->next) {
      if (!__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) && strcmp(job->name, wanted) == 0) {
        if (job->creating) {
          waiting = 1;
          pthread_cond_wait(&hey_named_jobs_cond, &hey_named_jobs_mutex);
          break;
        }
        found = hey_named_job_descriptor(job);
        break;
      }
    }
    if (!waiting) break;
  }
  pthread_mutex_unlock(&hey_named_jobs_mutex);
  hey_cstr_lease_close(&lease);
  return found;
}

HeyValue *hey_llvm_jobs_pal_lookup_value(HeyValue *name) {
  return hey_llvm_box_value(hey_jobs_pal_lookup_borrowed(name ? *name : hey_nil()));
}

HeyValue *hey_llvm_jobs_define_worker_value(const char *name, const char *worker_name, HeyLlvmWorkerFn fn,
                                            long count, long min_workers, long max_workers,
                                            long latency_target_ns, long capacity, long retries,
                                            long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms,
                                            long idempotency_capacity,
                                            HeyValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns) {
  HeyCstrLease lease;
  const char *journal_path = NULL;
  if (journal_path_value && journal_path_value->kind != HEY_NIL) {
    if (journal_path_value->kind != HEY_STRING || !hey_string_value_length(journal_path_value)) {
      hey_runtime_error("jobs.define journal_path must be a non-empty string");
      return hey_llvm_box_value(hey_nil());
    }
    journal_path = hey_cstr_lease_open(&lease, journal_path_value, "Jobs journal path");
    if (!journal_path) return hey_llvm_box_value(hey_nil());
  }
  HeyValue result = hey_jobs_define_worker_common(name, worker_name, NULL, NULL, NULL, fn,
                                                   count, min_workers, max_workers, latency_target_ns,
                                                   capacity, retries, result_capacity, dead_letter_capacity,
                                                   backoff_ms, max_backoff_ms,
                                                   idempotency_capacity,
                                                   journal_path, journal_compact_after,
                                                   partition_name, NULL, NULL, NULL, partition_fn,
                                                   partition_count, attempt_timeout_ns, 0, 0, 0);
  if (journal_path) hey_cstr_lease_close(&lease);
  return hey_llvm_box_value(result);
}

HEY_RT_INTERNAL HeyValue *hey_rt_jobs_ensure_worker_value(const char *name, const char *worker_name, HeyLlvmWorkerFn fn,
                                            long count, long min_workers, long max_workers,
                                            long latency_target_ns, long capacity, long retries,
                                            long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms,
                                            long idempotency_capacity,
                                            HeyValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns) {
  HeyCstrLease lease;
  const char *journal_path = NULL;
  if (journal_path_value && journal_path_value->kind != HEY_NIL) {
    if (journal_path_value->kind != HEY_STRING || !hey_string_value_length(journal_path_value)) {
      hey_runtime_error("Jobs.ensure journal_path must be a non-empty string");
      return hey_llvm_box_value(hey_nil());
    }
    journal_path = hey_cstr_lease_open(&lease, journal_path_value, "Jobs journal path");
    if (!journal_path) return hey_llvm_box_value(hey_nil());
  }
  HeyValue result = hey_jobs_define_or_ensure_worker_common(
      name, worker_name, NULL, NULL, NULL, fn,
      count, min_workers, max_workers, latency_target_ns,
      capacity, retries, result_capacity, dead_letter_capacity,
      backoff_ms, max_backoff_ms,
      idempotency_capacity,
      journal_path, journal_compact_after,
      partition_name, NULL, NULL, NULL, partition_fn,
      partition_count, attempt_timeout_ns, 0, 0, 0, 1);
  if (journal_path) hey_cstr_lease_close(&lease);
  return hey_llvm_box_value(result);
}

long hey_pool_option_check(const char *constructor, const char *option, long value, long minimum) {
  if (value < minimum) {
    char message[256];
    snprintf(message, sizeof(message), "%s option %s must be at least %ld, got %ld",
             constructor ? constructor : "pool", option ? option : "?", minimum, value);
    hey_runtime_error(message);
    return minimum;
  }
  return value;
}

HEY_RT_INTERNAL long hey_rt_constructor_int_option(HeyValue *value, long minimum, const char *constructor, const char *option) {
  if (value && (value->kind == HEY_BIGINT ||
      (value->kind == HEY_INT && (value->as.int_value < LONG_MIN || value->as.int_value > LONG_MAX)))) {
    hey_runtime_error("worker constructor option exceeds native integer range");
    return minimum;
  }

  if (!value || value->kind != HEY_INT) {
    char message[256];
    snprintf(message, sizeof(message), "%s option %s must be an Int", constructor ? constructor : "pool", option ? option : "?");
    hey_runtime_error(message);
    return minimum;
  }
  return hey_pool_option_check(constructor, option, value->as.int_value, minimum);
}

HeyValue *hey_llvm_worker_name_check(HeyValue *value) {
  if (!value || value->kind != HEY_STRING || !hey_string_value_length(value)) {
    hey_runtime_error("Jobs.define name must be a non-empty string");
    return hey_llvm_box_value(hey_nil());
  }
  if (!hey_cstr_range_require(hey_string_value_data(value), hey_string_value_length(value), "Job name"))
    return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_value_clone(*value));
}

int64_t hey_llvm_worker_integer_option(HeyValue *value, int64_t minimum,
                                     const char *constructor, const char *option) {
  if (minimum < LONG_MIN || minimum > LONG_MAX) {
    hey_runtime_error("worker constructor minimum exceeds native integer range");
    return 0;
  }
  return (int64_t)hey_rt_constructor_int_option(value, (long)minimum, constructor, option);
}

static long hey_worker_long_argument(int64_t value) {
  if (value < LONG_MIN || value > LONG_MAX) {
    hey_runtime_error("worker constructor argument exceeds native integer range");
    return 0;
  }
  return (long)value;
}

HeyValue *hey_llvm_workers_create_v3(const char *name, HeyLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                     int64_t scale_interval_ms, int64_t scale_down_idle_ms,
                                     int64_t min_workers, int64_t max_workers, int64_t latency_target_ns) {
  long c = hey_worker_long_argument(count);
  long cap = hey_worker_long_argument(capacity);
  long si = hey_worker_long_argument(scale_interval_ms);
  long sdi = hey_worker_long_argument(scale_down_idle_ms);
  long min_w = hey_worker_long_argument(min_workers);
  long max_w = hey_worker_long_argument(max_workers);
  long lat_ns = hey_worker_long_argument(latency_target_ns);
  if (!hey_pool_size_check("workers", c, min_w, max_w, lat_ns, si, sdi)) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_workers_create_common(name, NULL, NULL, NULL, fn, c, min_w, max_w, lat_ns, cap, HEY_COST_POOL_ITEM, si, sdi));
}

HeyValue *hey_llvm_workers_create_scaled64(const char *name, HeyLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                           int64_t scale_interval_ms, int64_t scale_down_idle_ms) {
  return hey_llvm_workers_create_v3(name, fn, count, capacity, scale_interval_ms, scale_down_idle_ms, 0, 0, 0);
}

HeyValue *hey_llvm_workers_create_fixed64(const char *name, HeyLlvmWorkerFn fn, int64_t count, int64_t capacity) {
  return hey_llvm_workers_create_scaled64(name, fn, count, capacity, 0, 0);
}

static HeyValue *hey_llvm_jobs_define_or_ensure_boxed_name_common(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                                                  int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                                                  int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                                                  int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                                                  HeyValue *journal_path_value, int64_t journal_compact_after,
                                                                  const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                                                  int64_t partition_count, int64_t attempt_timeout_ns,
                                                                  int64_t scale_interval_ms, int64_t scale_down_idle_ms,
                                                                  int ensure_if_running) {
  HeyCstrLease name_lease;
  const char *name = hey_cstr_lease_open(&name_lease, name_value, "Job name");
  if (!name) return hey_llvm_box_value(hey_nil());
  HeyCstrLease journal_lease;
  const char *journal_path = NULL;
  if (journal_path_value && journal_path_value->kind != HEY_NIL) {
    if (journal_path_value->kind != HEY_STRING || !hey_string_value_length(journal_path_value)) {
      hey_cstr_lease_close(&name_lease);
      hey_runtime_error(ensure_if_running ? "Jobs.ensure journal_path must be a non-empty string" : "jobs.define journal_path must be a non-empty string");
      return hey_llvm_box_value(hey_nil());
    }
    journal_path = hey_cstr_lease_open(&journal_lease, journal_path_value, "Jobs journal path");
    if (!journal_path) {
      hey_cstr_lease_close(&name_lease);
      return hey_llvm_box_value(hey_nil());
    }
  }
  long native_count = hey_worker_long_argument(count);
  long native_min_workers = hey_worker_long_argument(min_workers);
  long native_max_workers = hey_worker_long_argument(max_workers);
  long native_latency_target_ns = hey_worker_long_argument(latency_target_ns);
  long native_capacity = hey_worker_long_argument(capacity);
  long native_retries = hey_worker_long_argument(retries);
  long native_result_capacity = hey_worker_long_argument(result_capacity);
  long native_dead_letter_capacity = hey_worker_long_argument(dead_letter_capacity);
  long native_backoff_ms = hey_worker_long_argument(backoff_ms);
  long native_max_backoff_ms = hey_worker_long_argument(max_backoff_ms);
  long native_idempotency_capacity = hey_worker_long_argument(idempotency_capacity);
  long native_journal_compact_after = hey_worker_long_argument(journal_compact_after);
  long native_partition_count = hey_worker_long_argument(partition_count);
  long native_attempt_timeout_ns = hey_worker_long_argument(attempt_timeout_ns);
  long native_scale_interval_ms = hey_worker_long_argument(scale_interval_ms);
  long native_scale_down_idle_ms = hey_worker_long_argument(scale_down_idle_ms);
  HeyValue result = hey_jobs_define_or_ensure_worker_common(
      name, worker_name, NULL, NULL, NULL, fn,
      native_count, native_min_workers, native_max_workers, native_latency_target_ns,
      native_capacity, native_retries, native_result_capacity, native_dead_letter_capacity,
      native_backoff_ms, native_max_backoff_ms, native_idempotency_capacity,
      journal_path, native_journal_compact_after,
      partition_name, NULL, NULL, NULL, partition_fn,
      native_partition_count, native_attempt_timeout_ns, 0,
      native_scale_interval_ms, native_scale_down_idle_ms, ensure_if_running);
  if (journal_path) hey_cstr_lease_close(&journal_lease);
  hey_cstr_lease_close(&name_lease);
  return hey_llvm_box_value(result);
}

HeyValue *hey_llvm_jobs_define_boxed_name_v2(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             HeyValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms) {
  return hey_llvm_jobs_define_or_ensure_boxed_name_common(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, scale_interval_ms, scale_down_idle_ms, 0);
}

HeyValue *hey_llvm_jobs_ensure_boxed_name_v2(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             HeyValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms) {
  return hey_llvm_jobs_define_or_ensure_boxed_name_common(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, scale_interval_ms, scale_down_idle_ms, 1);
}

HeyValue *hey_llvm_jobs_define_boxed_name(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            HeyValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns) {
  return hey_llvm_jobs_define_boxed_name_v2(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, 0, 0);
}

HeyValue *hey_llvm_jobs_ensure_boxed_name(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            HeyValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns) {
  return hey_llvm_jobs_ensure_boxed_name_v2(
      name_value, worker_name, fn, count, min_workers, max_workers, latency_target_ns, capacity,
      retries, result_capacity, dead_letter_capacity, backoff_ms, max_backoff_ms, idempotency_capacity,
      journal_path_value, journal_compact_after, partition_name, partition_fn,
      partition_count, attempt_timeout_ns, 0, 0);
}

HeyValue hey_jobs_named_enqueue_builtin(HeyValue descriptor, HeyValue payload) {
  if (atomic_load_explicit(&hey_jobs_cluster_active, memory_order_acquire) && !hey_jobs_cluster_bypass) {
    HeyValue routed = hey_jobs_cluster_call("enqueue", hey_value_clone(descriptor), hey_value_clone(payload), hey_nil());
    if (routed.kind != HEY_NIL) {
      hey_value_release(descriptor);
      hey_value_release(payload);
      return routed;
    }
    hey_value_release(routed);
  }
  unsigned long id = hey_named_job_id(descriptor);
  HeyJobSlot *job = hey_named_job_find(id);
  if (!job) { hey_value_release(payload); return hey_nil(); }

  long p_idx = hey_named_job_partition_index(job, payload);
  if (hey_jobs_pal_is_registered()) {
    pthread_mutex_lock(&job->mutex);
    if (job->state.kind != HEY_JSON) {
      pthread_mutex_unlock(&job->mutex);
      hey_jobs_pal_init_slot(job);
      pthread_mutex_lock(&job->mutex);
    }
    int is_stopped = __atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0;
    HeyJsonObject *begin_arg = hey_json_object_new();
    hey_json_object_set_take(begin_arg, "payload", hey_value_copy_isolated(payload));
    hey_json_object_set_take(begin_arg, "partition", hey_int(p_idx));
    hey_json_object_set_take(begin_arg, "stopped", hey_bool(is_stopped));
    HeyValue begin_res = hey_jobs_pal_step_locked(job, "enqueue_begin", hey_json_value_take(begin_arg));
    if (hey_json_bool_field(begin_res, "duplicate")) {
      HeyValue dup_out = hey_jobs_pal_take_out_isolated(begin_res);
      pthread_mutex_unlock(&job->mutex);
      hey_value_release(payload);
      return dup_out;
    }
    if (p_idx >= 0 && p_idx < job->partition_count) job->partition_enqueued[p_idx]++;
    int do_schedule = hey_json_bool_field(begin_res, "schedule");
    long rid = hey_json_long_field(begin_res, "receipt_id", 1);
    int journal_ok = hey_json_bool_field(begin_res, "journal_ok");
    hey_value_release(begin_res);
    HeyNamedJobCompletion *completion = NULL;
    if (do_schedule) {
      completion = (HeyNamedJobCompletion *)hey_xmalloc(sizeof(HeyNamedJobCompletion));
      completion->job = job;
      completion->receipt_id = (unsigned long)rid;
      completion->attempt = 1;
      completion->partition_index = p_idx;
      completion->payload = hey_value_copy_isolated(payload);
    }
    pthread_mutex_unlock(&job->mutex);
    hey_value_release(payload);
    int accepted = do_schedule && completion && hey_named_job_schedule_attempt(completion);
    if (!accepted && completion) hey_named_job_cancel_completion(completion);
    pthread_mutex_lock(&job->mutex);
    HeyJsonObject *fin_arg = hey_json_object_new();
    hey_json_object_set_take(fin_arg, "receipt_id", hey_int(rid));
    hey_json_object_set_take(fin_arg, "accepted", hey_bool(accepted));
    hey_json_object_set_take(fin_arg, "journal_ok", hey_bool(journal_ok));
    hey_json_object_set_take(fin_arg, "stopped", hey_bool(__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0));
    hey_json_object_set_take(fin_arg, "partition", hey_int(p_idx));
    HeyValue fin_res = hey_jobs_pal_step_locked(job, "enqueue_finish", hey_json_value_take(fin_arg));
    HeyValue receipt_out = hey_jobs_pal_take_out_isolated(fin_res);
    pthread_mutex_unlock(&job->mutex);
    return receipt_out;
  }

  /* Minimal fallback for standalone C harnesses. */
  pthread_mutex_lock(&job->mutex);
  HeyJobFallbackReceipt *rec = (HeyJobFallbackReceipt *)hey_xmalloc(sizeof(HeyJobFallbackReceipt));
  memset(rec, 0, sizeof(*rec));
  rec->id = job->fallback_next_id++;
  rec->accepted = !__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE);
  rec->value = hey_nil();
  rec->next = job->fallback_head;
  job->fallback_head = rec;
  unsigned long rid = rec->id;
  HeyNamedJobCompletion *completion = NULL;
  if (rec->accepted) {
    completion = (HeyNamedJobCompletion *)hey_xmalloc(sizeof(HeyNamedJobCompletion));
    completion->job = job;
    completion->receipt_id = rid;
    completion->attempt = 1;
    completion->partition_index = p_idx;
    completion->payload = hey_value_copy_isolated(payload);
  }
  pthread_mutex_unlock(&job->mutex);
  hey_value_release(payload);
  int accepted = completion && hey_named_job_schedule_attempt(completion);
  if (!accepted && completion) hey_named_job_cancel_completion(completion);
  pthread_mutex_lock(&job->mutex);
  if (!accepted) {
    rec->accepted = 0;
    rec->done = 1;
    rec->error = hey_strdup("queue_full");
    pthread_cond_broadcast(&job->cond);
  }
  HeyJsonObject *receipt = hey_json_object_new();
  hey_json_object_set_take(receipt, "kind", hey_string("job_receipt"));
  hey_json_object_set_take(receipt, "job", hey_string(job->name));
  hey_json_object_set_take(receipt, "id", hey_int((long)rid));
  hey_json_object_set_take(receipt, "status", hey_string(accepted ? "queued" : "rejected"));
  hey_json_object_set_take(receipt, "accepted", hey_bool(accepted));
  hey_json_object_set_take(receipt, "duplicate", hey_bool(0));
  hey_json_object_set_take(receipt, "retries", hey_int(job->max_retries));
  pthread_mutex_unlock(&job->mutex);
  return hey_json_value_take(receipt);
}

static unsigned long hey_named_receipt_id(HeyValue receipt) {
  if (receipt.kind == HEY_INT) return (unsigned long)(receipt.as.int_value > 0 ? receipt.as.int_value : 0);
  if (receipt.kind != HEY_JSON) { hey_value_release(receipt); return 0; }
  HeyValue id = hey_json_get_key(receipt, "id");
  unsigned long out = id.kind == HEY_INT && id.as.int_value > 0 ? (unsigned long)id.as.int_value : 0;
  hey_value_release(id);
  return out;
}

static HeyValue hey_job_unknown_result_value(const char *job_name) {
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string("job_result"));
  hey_json_object_set_take(out, "job", hey_string(job_name ? job_name : ""));
  hey_json_object_set_take(out, "id", hey_int(0));
  hey_json_object_set_take(out, "attempts", hey_int(0));
  hey_json_object_set_take(out, "status", hey_string("unknown"));
  hey_json_object_set_take(out, "ok", hey_bool(0));
  hey_json_object_set_take(out, "error", hey_string("unknown_receipt"));
  return hey_json_value_take(out);
}

HeyValue hey_jobs_named_result_builtin(HeyValue descriptor, HeyValue receipt, HeyValue timeout_ms) {
  if (atomic_load_explicit(&hey_jobs_cluster_active, memory_order_acquire) && !hey_jobs_cluster_bypass) {
    HeyValue routed = hey_jobs_cluster_call("result", hey_value_clone(descriptor), hey_value_clone(receipt), hey_value_clone(timeout_ms));
    if (routed.kind != HEY_NIL) {
      hey_value_release(descriptor);
      hey_value_release(receipt);
      hey_value_release(timeout_ms);
      return routed;
    }
    hey_value_release(routed);
  }
  unsigned long id = hey_named_job_id(descriptor);
  unsigned long receipt_id = hey_named_receipt_id(receipt);
  long timeout = timeout_ms.kind == HEY_INT && timeout_ms.as.int_value > 0 ? timeout_ms.as.int_value : 0;
  hey_value_release(timeout_ms);
  HeyJobSlot *job = hey_named_job_find(id);
  if (!job) return hey_job_unknown_result_value("");

  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += timeout / 1000;
  deadline.tv_nsec += (long)(timeout % 1000) * 1000000L;
  if (deadline.tv_nsec >= 1000000000L) {
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
  }

  pthread_mutex_lock(&job->mutex);
  if (hey_jobs_pal_is_registered() && job->state.kind == HEY_JSON) {
    HeyValue poll_res = hey_jobs_pal_step_locked(job, "result_poll", hey_int((long)receipt_id));
    int need_wait = hey_json_bool_field(poll_res, "wait");
    if (need_wait && timeout > 0) {
      hey_value_release(poll_res);
      pthread_mutex_unlock(&job->mutex);
      hey_worker_before_blocking();
      pthread_mutex_lock(&job->mutex);
      for (;;) {
        poll_res = hey_jobs_pal_step_locked(job, "result_poll", hey_int((long)receipt_id));
        if (!hey_json_bool_field(poll_res, "wait")) break;
        hey_value_release(poll_res);
        int rc = pthread_cond_timedwait(&job->cond, &job->mutex, &deadline);
        if (rc == ETIMEDOUT) {
          poll_res = hey_jobs_pal_step_locked(job, "result_poll", hey_int((long)receipt_id));
          break;
        }
      }
    }
    HeyValue out = hey_jobs_pal_take_out_isolated(poll_res);
    pthread_mutex_unlock(&job->mutex);
    return out;
  }

  /* Minimal fallback for standalone C harnesses. */
  HeyJobFallbackReceipt *rec = NULL;
  for (HeyJobFallbackReceipt *it = job->fallback_head; it; it = it->next) {
    if (it->id == receipt_id) { rec = it; break; }
  }
  if (rec && rec->accepted && !rec->done && timeout > 0) {
    pthread_mutex_unlock(&job->mutex);
    hey_worker_before_blocking();
    pthread_mutex_lock(&job->mutex);
    while (rec->accepted && !rec->done) {
      if (pthread_cond_timedwait(&job->cond, &job->mutex, &deadline) == ETIMEDOUT) break;
    }
  }
  if (!rec) {
    pthread_mutex_unlock(&job->mutex);
    return hey_job_unknown_result_value(job->name);
  }
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string("job_result"));
  hey_json_object_set_take(out, "job", hey_string(job->name));
  hey_json_object_set_take(out, "id", hey_int((long)rec->id));
  hey_json_object_set_take(out, "attempts", hey_int(1));
  if (!rec->accepted) {
    hey_json_object_set_take(out, "status", hey_string("rejected"));
    hey_json_object_set_take(out, "ok", hey_bool(0));
    hey_json_object_set_take(out, "error", hey_string(rec->error ? rec->error : "queue_full"));
  } else if (!rec->done) {
    hey_json_object_set_take(out, "status", hey_string("timeout"));
    hey_json_object_set_take(out, "ok", hey_bool(0));
    hey_json_object_set_take(out, "error", hey_string("timeout"));
  } else if (rec->failed) {
    hey_json_object_set_take(out, "status", hey_string("failed"));
    hey_json_object_set_take(out, "ok", hey_bool(0));
    hey_json_object_set_take(out, "error", hey_string(rec->error ? rec->error : "worker_failed"));
  } else {
    hey_json_object_set_take(out, "status", hey_string("completed"));
    hey_json_object_set_take(out, "ok", hey_bool(1));
    hey_json_object_set_take(out, "value", hey_value_clone(rec->value));
  }
  pthread_mutex_unlock(&job->mutex);
  return hey_json_value_take(out);
}

HeyValue hey_jobs_pal_wait_result_borrowed(HeyValue descriptor, HeyValue receipt, HeyValue timeout_ms) {
  return hey_jobs_named_result_builtin(hey_value_clone(descriptor), hey_value_clone(receipt), hey_value_clone(timeout_ms));
}

HeyValue *hey_llvm_jobs_pal_wait_result_value(HeyValue *job, HeyValue *receipt, HeyValue *timeout_ms) {
  return hey_llvm_box_value(hey_jobs_pal_wait_result_borrowed(
      job ? *job : hey_nil(),
      receipt ? *receipt : hey_int(0),
      timeout_ms ? *timeout_ms : hey_int(0)));
}

HeyValue hey_jobs_pal_cancel_borrowed(HeyValue descriptor, HeyValue receipt) {
  if (atomic_load_explicit(&hey_jobs_cluster_active, memory_order_acquire) && !hey_jobs_cluster_bypass) {
    HeyValue routed = hey_jobs_cluster_call("cancel", hey_value_clone(descriptor), hey_value_clone(receipt), hey_nil());
    if (routed.kind != HEY_NIL) return routed;
    hey_value_release(routed);
  }
  unsigned long id = hey_named_job_id(hey_value_clone(descriptor));
  long rid = receipt.kind == HEY_INT && receipt.as.int_value > 0 ? receipt.as.int_value : 0;
  HeyJobSlot *job = hey_named_job_find(id);
  if (!job) {
    HeyJsonObject *out = hey_json_object_new();
    hey_json_object_set_take(out, "kind", hey_string("job_cancel"));
    hey_json_object_set_take(out, "id", hey_int(rid));
    hey_json_object_set_take(out, "cancelled", hey_bool(0));
    hey_json_object_set_take(out, "status", hey_string("unknown"));
    return hey_json_value_take(out);
  }
  pthread_mutex_lock(&job->mutex);
  HeyValue res = hey_jobs_pal_step_locked(job, "cancel_request", hey_int(rid));
  HeyValue out = hey_jobs_pal_take_out_isolated(res);
  /* L-ACT-17/27: graceful drain (default 5s, HEY_JOBS_CANCEL_GRACE_MS) followed by safepoint interrupt on active attempt. */
  if (rid > 0) {
    unsigned long long grace_ns = hey_jobs_cancel_grace_ns();
    for (HeyJobActiveAttempt *a = job->active_attempts; a; a = a->next) {
      if (a->receipt_id == (unsigned long)rid && !a->cancel_armed && a->deadline) {
        a->cancel_armed = 1;
        hey_unit_deadline_arm_cancel_after(a->deadline, grace_ns, HEY_UNIT_REASON_CANCELLED);
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  return out;
}

HeyValue *hey_llvm_jobs_pal_cancel_value(HeyValue *job, HeyValue *receipt) {
  return hey_llvm_box_value(hey_jobs_pal_cancel_borrowed(job ? *job : hey_nil(), receipt ? *receipt : hey_int(0)));
}

HeyValue hey_jobs_pal_dead_letters_borrowed(HeyValue descriptor) {
  if (atomic_load_explicit(&hey_jobs_cluster_active, memory_order_acquire) && !hey_jobs_cluster_bypass) {
    HeyValue routed = hey_jobs_cluster_call("dead_letters", hey_value_clone(descriptor), hey_nil(), hey_nil());
    if (routed.kind != HEY_NIL) return routed;
    hey_value_release(routed);
  }
  unsigned long id = hey_named_job_id(hey_value_clone(descriptor));
  HeyJobSlot *job = hey_named_job_find(id);
  if (!job) return hey_json_empty_array();
  pthread_mutex_lock(&job->mutex);
  HeyValue res = hey_jobs_pal_step_locked(job, "dead_letters", hey_nil());
  HeyValue out = hey_jobs_pal_take_out_isolated(res);
  pthread_mutex_unlock(&job->mutex);
  return out;
}

HeyValue *hey_llvm_jobs_pal_dead_letters_value(HeyValue *job) {
  return hey_llvm_box_value(hey_jobs_pal_dead_letters_borrowed(job ? *job : hey_nil()));
}

HeyValue hey_jobs_named_status_builtin(HeyValue descriptor) {
  unsigned long id = hey_named_job_id(descriptor);
  HeyJobSlot *job = hey_named_job_find(id);
  if (!job) return hey_nil();
  HeyValue pool_status = hey_workers_status_builtin(hey_value_clone(job->pool));
  pthread_mutex_lock(&job->mutex);
  HeyJsonArray *partition_load = hey_json_array_new();
  for (long i = 0; i < job->partition_count; i++) hey_json_array_append_take(partition_load, hey_int((long)job->partition_enqueued[i]));
  HeyJsonObject *arg = hey_json_object_new();
  hey_json_object_set_take(arg, "pool", pool_status);
  hey_json_object_set_take(arg, "partition_waits", hey_int((long)job->partition_waits));
  hey_json_object_set_take(arg, "partition_wait_max_ns", hey_int((long)job->partition_wait_max_ns));
  hey_json_object_set_take(arg, "partition_enqueued", hey_json_array_value_take(partition_load));
  hey_json_object_set_take(arg, "stopped", hey_bool(__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) != 0));
  HeyValue res = hey_jobs_pal_step_locked(job, "status", hey_json_value_take(arg));
  HeyValue out = hey_jobs_pal_take_out_isolated(res);
  pthread_mutex_unlock(&job->mutex);
  return out;
}

HeyValue hey_jobs_named_stop_builtin(HeyValue descriptor) {
  unsigned long id = hey_named_job_id(descriptor);
  HeyJobSlot *job = hey_named_job_find(id);
  if (!job) return hey_bool(0);
  pthread_mutex_lock(&job->mutex);
  __atomic_store_n(&job->stopped, 1, __ATOMIC_RELEASE);
  if (hey_jobs_pal_is_registered() && job->state.kind == HEY_JSON) {
    hey_value_release(hey_jobs_pal_step_locked(job, "stop_mark", hey_nil()));
  }
  {
    unsigned long long grace_ns = hey_jobs_cancel_grace_ns();
    for (HeyJobActiveAttempt *a = job->active_attempts; a; a = a->next) {
      if (!a->cancel_armed && a->deadline) {
        a->cancel_armed = 1;
        hey_unit_deadline_arm_cancel_after(a->deadline, grace_ns, HEY_UNIT_REASON_CANCELLED);
      }
    }
  }
  pthread_mutex_unlock(&job->mutex);
  hey_named_job_cancel_pending_retries(job);
  return hey_workers_stop_builtin(hey_value_clone(job->pool));
}

HeyValue hey_jobs_test_clock_set_builtin(HeyValue milliseconds) {
  long ms = milliseconds.kind == HEY_INT ? milliseconds.as.int_value : 0;
  hey_value_release(milliseconds);
  if (ms < 0) ms = 0;
  pthread_mutex_lock(&hey_jobs_test_clock_mutex);
  hey_jobs_test_clock_enabled = 1;
  hey_jobs_test_clock_ns = (unsigned long long)ms * 1000000ULL;
  pthread_mutex_unlock(&hey_jobs_test_clock_mutex);
  hey_stateless_worker_scaler_signal();
  pthread_mutex_lock(&hey_named_job_retry_mutex);
  pthread_cond_broadcast(&hey_named_job_retry_cond);
  pthread_mutex_unlock(&hey_named_job_retry_mutex);
  return hey_int(ms);
}

HeyValue hey_jobs_test_clock_advance_builtin(HeyValue milliseconds) {
  long ms = milliseconds.kind == HEY_INT ? milliseconds.as.int_value : 0;
  hey_value_release(milliseconds);
  if (ms < 0) ms = 0;
  pthread_mutex_lock(&hey_jobs_test_clock_mutex);
  if (!hey_jobs_test_clock_enabled) hey_jobs_test_clock_enabled = 1;
  hey_jobs_test_clock_ns += (unsigned long long)ms * 1000000ULL;
  unsigned long long now = hey_jobs_test_clock_ns;
  pthread_mutex_unlock(&hey_jobs_test_clock_mutex);
  hey_stateless_worker_scaler_signal();
  pthread_mutex_lock(&hey_named_job_retry_mutex);
  pthread_cond_broadcast(&hey_named_job_retry_cond);
  pthread_mutex_unlock(&hey_named_job_retry_mutex);
  return hey_int((long)(now / 1000000ULL));
}

HeyValue hey_jobs_pal_test_clock_borrowed(HeyValue action, HeyValue milliseconds) {
  if (action.kind == HEY_INT && action.as.int_value == 1)
    return hey_jobs_test_clock_advance_builtin(hey_value_clone(milliseconds));
  return hey_jobs_test_clock_set_builtin(hey_value_clone(milliseconds));
}

HeyValue *hey_llvm_jobs_pal_test_clock_value(HeyValue *action, HeyValue *milliseconds) {
  return hey_llvm_box_value(hey_jobs_pal_test_clock_borrowed(
      action ? *action : hey_int(0),
      milliseconds ? *milliseconds : hey_int(0)));
}


HEY_RT_INTERNAL void hey_named_jobs_cleanup(void) {
  pthread_mutex_lock(&hey_named_jobs_mutex);
  HeyJobSlot *job = hey_named_jobs;
  hey_named_jobs = NULL;
  pthread_mutex_unlock(&hey_named_jobs_mutex);
  while (job) {
    HeyJobSlot *next = job->next;
    HeyJobFallbackReceipt *rec = job->fallback_head;
    while (rec) {
      HeyJobFallbackReceipt *rec_next = rec->next;
      hey_value_release(rec->value);
      free(rec->error);
      free(rec);
      rec = rec_next;
    }
    hey_value_release(job->state);
    hey_value_release(job->pool);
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
  pthread_mutex_lock(&hey_jobs_pal_mutex);
  hey_value_release(hey_jobs_pal_step_fn);
  hey_jobs_pal_step_fn = hey_nil();
  hey_jobs_pal_invoker = NULL;
  atomic_store_explicit(&hey_jobs_pal_ready, 0, memory_order_release);
  pthread_mutex_unlock(&hey_jobs_pal_mutex);
}

HEY_RT_INTERNAL void hey_stateless_worker_pools_prepare_shutdown(void) {
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  for (HeyStatelessWorkerPool *pool = hey_stateless_worker_pools; pool; pool = pool->next) {
    pthread_mutex_lock(&pool->mutex);
    pool->closed = 1;
    HeyWorkerTask *task = pool->head;
    pool->head = NULL;
    pool->tail = NULL;
    pool->queued = 0;
    pthread_mutex_unlock(&pool->mutex);
    while (task) {
      HeyWorkerTask *next = task->next;
      hey_value_release(task->message);
      if (task->cancel) task->cancel(task->completion_context);
      free(task);
      task = next;
    }
  }
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
}

typedef struct HeyMapParallelBatch {
  HeyValue *inputs;
  HeyValue *results;
  HeyValue *fn_copies;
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
  HeyFailureKind failure_kind;
  char *failure_reason;
  struct HeyMapParallelBatch *next;
} HeyMapParallelBatch;

#define HEY_MAP_PARALLEL_MAX_THREADS 128u
static pthread_mutex_t hey_map_parallel_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hey_map_parallel_work_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t hey_map_parallel_done_cond = PTHREAD_COND_INITIALIZER;
static pthread_t hey_map_parallel_threads[HEY_MAP_PARALLEL_MAX_THREADS];
static size_t hey_map_parallel_live = 0;
static int hey_map_parallel_stopping = 0;
static HeyMapParallelBatch *hey_map_parallel_head = NULL;

static HeyValue hey_map_parallel_run_raw_item(HeyValue *fn_copy, HeyValue item_val,
                                              int *failed_out, HeyFailureKind *fkind_out, char **freason_out) {
  HeyValue *volatile item_box = NULL;
  HeyRuntimeRecovery recovery;
  hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
  hey_runtime_recovery_push(&recovery);
  hey_runtime_error_silence_push();
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    if (item_box) hey_llvm_release_value_ptr(item_box);
    *failed_out = 1;
    *fkind_out = hey_runtime_last_failure_kind();
    *freason_out = hey_runtime_failure_reason();
    return hey_nil();
  }
  item_box = hey_llvm_box_value(item_val);
  HeyCallable *def = (fn_copy && fn_copy->kind == HEY_CALLABLE) ? fn_copy->as.callable_value : NULL;
  long bound = fn_copy ? hey_callable_bound_count(*fn_copy) : 0;
  HeyValue *argv[1] = { item_box };
  HeyValue *ret_box = NULL;
  if (def && def->entry != NULL && def->binding == HEY_CALLABLE_BINDS_BY_POSITION &&
      def->arity == 1 && bound == 0) {
    ret_box = def->entry(argv, 1);
  } else {
    ret_box = hey_llvm_callable_call_value(fn_copy, "Streams", argv, 1);
  }
  hey_llvm_release_value_ptr(item_box);
  item_box = NULL;
  HeyValue raw = hey_runtime_take_boxed_value(ret_box, hey_nil());
  hey_runtime_error_silence_pop();
  hey_runtime_recovery_pop(&recovery, 0);
  *failed_out = 0;
  return raw;
}

static HeyValue hey_map_parallel_run_item(HeyValue *fn_copy, HeyValue item_val, long idx, int pass_index) {
  HeyValue *volatile item_box = NULL;
  HeyValue *volatile idx_box = NULL;
  HeyRuntimeRecovery recovery;
  hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
  hey_runtime_recovery_push(&recovery);
  hey_runtime_error_silence_push();
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    if (item_box) hey_llvm_release_value_ptr(item_box);
    if (idx_box) hey_llvm_release_value_ptr(idx_box);
    char *reason = hey_runtime_failure_reason();
    HeyValue failed = hey_result_error_cstr(hey_failure_kind_name(hey_runtime_last_failure_kind()), reason);
    free(reason);
    return failed;
  }
  item_box = hey_llvm_box_value(item_val);
  HeyValue *argv[2] = { item_box, NULL };
  long argc = 1;
  if (pass_index) {
    idx_box = hey_llvm_int_value((int64_t)idx);
    argv[1] = idx_box;
    argc = 2;
  }
  HeyValue *ret_box = hey_llvm_callable_call_value(fn_copy, "Workers.map_parallel", argv, argc);
  hey_llvm_release_value_ptr(item_box);
  item_box = NULL;
  if (idx_box) {
    hey_llvm_release_value_ptr(idx_box);
    idx_box = NULL;
  }
  HeyValue raw = hey_runtime_take_boxed_value(ret_box, hey_nil());
  hey_runtime_error_silence_pop();
  hey_runtime_recovery_pop(&recovery, 0);
  if (hey_object_kind_is(raw, "result")) return raw;
  return hey_result_ok_take(raw);
}

static int hey_map_parallel_claim_locked(HeyMapParallelBatch **batch_out, size_t *start_out, size_t *end_out, size_t *slot_out) {
  for (HeyMapParallelBatch *b = hey_map_parallel_head; b; b = b->next) {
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

static void hey_map_parallel_exec_range(HeyMapParallelBatch *batch, HeyValue *fn_ptr, size_t start, size_t end) {
  int pass_idx = (int)batch->pass_index;
  int raw_mode = batch->raw_mode;
  HeyValue local_items[64];
  size_t span = end - start;
  for (size_t k = 0; k < span; k++) {
    local_items[k] = batch->inputs[start + k];
    batch->inputs[start + k] = hey_nil();
  }
  pthread_mutex_unlock(&hey_map_parallel_mutex);

  HeyValue local_res[64];
  int item_failed = 0;
  HeyFailureKind fkind = HEY_FAILURE_NATIVE;
  char *freason = NULL;
  size_t ran = 0;
  for (size_t k = 0; k < span; k++) {
    if (raw_mode) {
      local_res[k] = hey_map_parallel_run_raw_item(fn_ptr, local_items[k], &item_failed, &fkind, &freason);
      ran++;
      if (item_failed) {
        for (size_t r = k + 1; r < span; r++) hey_value_release(local_items[r]);
        break;
      }
    } else {
      local_res[k] = hey_map_parallel_run_item(fn_ptr, local_items[k], (long)(start + k), pass_idx);
      ran++;
    }
  }

  pthread_mutex_lock(&hey_map_parallel_mutex);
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

static void *hey_map_parallel_worker_main(void *arg) {
  (void)arg;
  hey_safepoint_thread_start();
  hey_alloc_shard_bind_thread();
  int idle_collected = 1;
  pthread_mutex_lock(&hey_map_parallel_mutex);
  for (;;) {
    HeyMapParallelBatch *batch = NULL;
    size_t start = 0, end = 0, slot = 0;
    if (!hey_map_parallel_stopping && hey_map_parallel_claim_locked(&batch, &start, &end, &slot)) {
      HeyValue *fn_ptr = &batch->fn_copies[slot];
      hey_map_parallel_exec_range(batch, fn_ptr, start, end);
      idle_collected = 0;
      batch->fn_in_use[slot] = 0;
      if (batch->completed >= batch->count || batch->has_failure) {
        pthread_cond_broadcast(&hey_map_parallel_done_cond);
      } else if (batch->next_index < batch->count) {
        pthread_cond_signal(&hey_map_parallel_work_cond);
      }
      continue;
    }
    if (hey_map_parallel_stopping) break;
    if (!idle_collected) {
      idle_collected = 1;
      pthread_mutex_unlock(&hey_map_parallel_mutex);
      hey_thread_idle_collect();
      pthread_mutex_lock(&hey_map_parallel_mutex);
      continue;
    }
    pthread_cond_wait(&hey_map_parallel_work_cond, &hey_map_parallel_mutex);
  }
  pthread_mutex_unlock(&hey_map_parallel_mutex);
  return NULL;
}

static void hey_map_parallel_ensure_threads_locked(size_t wanted) {
  if (hey_map_parallel_stopping) return;
  if (wanted > HEY_MAP_PARALLEL_MAX_THREADS) wanted = HEY_MAP_PARALLEL_MAX_THREADS;
  if (wanted > hey_map_parallel_live) {
    atomic_store_explicit(&hey_concurrent_user_threads, 1, memory_order_release);
    const pthread_attr_t *attr = hey_default_worker_thread_attr(0);
    while (hey_map_parallel_live < wanted) {
      pthread_t tid;
      if (pthread_create(&tid, attr, hey_map_parallel_worker_main, NULL) != 0) break;
      hey_map_parallel_threads[hey_map_parallel_live++] = tid;
    }
  }
}

static void hey_map_parallel_pool_shutdown(void) {
  pthread_t to_join[HEY_MAP_PARALLEL_MAX_THREADS];
  size_t count = 0;
  pthread_mutex_lock(&hey_map_parallel_mutex);
  if (hey_map_parallel_live > 0) {
    hey_map_parallel_stopping = 1;
    count = hey_map_parallel_live;
    memcpy(to_join, hey_map_parallel_threads, count * sizeof(pthread_t));
    hey_map_parallel_live = 0;
    pthread_cond_broadcast(&hey_map_parallel_work_cond);
  }
  pthread_mutex_unlock(&hey_map_parallel_mutex);
  for (size_t i = 0; i < count; i++) pthread_join(to_join[i], NULL);
}

HeyValue *hey_llvm_workers_map_parallel_value(HeyValue *items_box, HeyValue *fn_box, long concurrency) {
  hey_turn_flush_sends();
  HeyValue items_v = items_box ? *items_box : hey_nil();
  HeyValue fn_v = fn_box ? *fn_box : hey_nil();
  if (items_v.kind != HEY_ARRAY || !items_v.as.array_value) {
    hey_runtime_error("Workers.map_parallel expects an Array of items");
    return hey_llvm_nil_value();
  }
  if (fn_v.kind != HEY_CALLABLE || !fn_v.as.callable_value) {
    hey_runtime_error("Workers.map_parallel expects a callable function");
    return hey_llvm_nil_value();
  }
  long min_pos = -1, max_pos = -1;
  hey_callable_positional_range(fn_v, &min_pos, &max_pos);
  if (min_pos > 2 || max_pos < 1) {
    hey_runtime_error("Workers.map_parallel callable must accept 1 or 2 arguments");
    return hey_llvm_nil_value();
  }
  HeyJsonArray *arr = items_v.as.array_value;
  size_t count = arr->count;
  if (count == 0) {
    return hey_llvm_box_value(hey_json_empty_array());
  }
  size_t default_conc = hey_default_worker_count();
  if (default_conc < 1) default_conc = 4;
  size_t eff_conc = concurrency > 0 ? (size_t)concurrency : default_conc;
  if (eff_conc > count) eff_conc = count;
  if (eff_conc > HEY_MAP_PARALLEL_MAX_THREADS) eff_conc = HEY_MAP_PARALLEL_MAX_THREADS;

  int pass_index = (max_pos >= 2) ? 1 : 0;
  if (eff_conc == 1) {
    HeyJsonArray *out = hey_json_array_new();
    hey_json_array_resize_storage(out, count, HEY_ARRAY_REPR_BOXED);
    HeyValue local_fn = hey_value_copy_isolated(fn_v);
    for (size_t i = 0; i < count; i++) {
      HeyValue elem = hey_json_array_clone_elem(arr, i);
      hey_json_array_append_take(out, hey_map_parallel_run_item(&local_fn, elem, (long)i, pass_index));
    }
    hey_value_release(local_fn);
    return hey_llvm_box_value(hey_json_array_value_take(out));
  }

  HeyMapParallelBatch batch;
  memset(&batch, 0, sizeof(batch));
  batch.count = count;
  batch.fn_slots = eff_conc;
  batch.pass_index = pass_index;
  size_t csz = count / (eff_conc * 4u);
  if (csz < 1u) csz = 1u;
  if (csz > 64u) csz = 64u;
  batch.chunk_size = csz;
  batch.inputs = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * count);
  batch.results = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * count);
  batch.fn_copies = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * eff_conc);
  batch.fn_in_use = (unsigned char *)calloc(eff_conc, 1);
  for (size_t i = 0; i < count; i++) {
    int elem_rel = 0;
    HeyValue elem = hey_json_array_borrow_elem(arr, i, &elem_rel);
    batch.inputs[i] = hey_value_copy_isolated(elem);
    if (elem_rel) hey_value_release(elem);
    batch.results[i] = hey_nil();
  }
  for (size_t s = 0; s < eff_conc; s++) {
    batch.fn_copies[s] = hey_value_copy_isolated(fn_v);
  }
  HeyValue caller_fn = hey_value_copy_isolated(fn_v);

  hey_worker_before_blocking();
  pthread_mutex_lock(&hey_map_parallel_mutex);
  hey_map_parallel_ensure_threads_locked(eff_conc);
  HeyMapParallelBatch **tail = &hey_map_parallel_head;
  while (*tail) tail = &(*tail)->next;
  *tail = &batch;
  pthread_cond_broadcast(&hey_map_parallel_work_cond);

  while (batch.completed < count) {
    if (batch.next_index < count) {
      size_t start = batch.next_index;
      size_t rem = count - start;
      size_t take = rem < batch.chunk_size ? rem : batch.chunk_size;
      batch.next_index = start + take;
      hey_map_parallel_exec_range(&batch, &caller_fn, start, start + take);
      if (batch.completed >= count) pthread_cond_broadcast(&hey_map_parallel_done_cond);
      continue;
    }
    pthread_cond_wait(&hey_map_parallel_done_cond, &hey_map_parallel_mutex);
  }
  HeyMapParallelBatch **unlink_p = &hey_map_parallel_head;
  while (*unlink_p && *unlink_p != &batch) unlink_p = &(*unlink_p)->next;
  if (*unlink_p) *unlink_p = batch.next;
  pthread_mutex_unlock(&hey_map_parallel_mutex);

  hey_value_release(caller_fn);
  for (size_t s = 0; s < eff_conc; s++) hey_value_release(batch.fn_copies[s]);
  for (size_t i = 0; i < count; i++) hey_value_release(batch.inputs[i]);
  HeyJsonArray *out = hey_json_array_new();
  hey_json_array_resize_storage(out, count, HEY_ARRAY_REPR_BOXED);
  for (size_t i = 0; i < count; i++) {
    HeyValue isolated_res = hey_value_copy_isolated(batch.results[i]);
    hey_value_release(batch.results[i]);
    hey_json_array_append_take(out, isolated_res);
  }
  free(batch.inputs);
  free(batch.results);
  free(batch.fn_copies);
  free(batch.fn_in_use);
  return hey_llvm_box_value(hey_json_array_value_take(out));
}

HEY_RT_INTERNAL void hey_stateless_worker_pools_cleanup(void) {
  hey_map_parallel_pool_shutdown();
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  HeyStatelessWorkerPool *pool = hey_stateless_worker_pools;
  hey_stateless_worker_pools = NULL;
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
  while (pool) {
    HeyStatelessWorkerPool *next = pool->next;
    for (long i = 0; i < pool->max_workers; i++) hey_value_release(pool->actors[i]);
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



HEY_RT_INTERNAL void hey_workers_jobs_reset_init_state(void) {
  if (!hey_named_job_retry_started) hey_named_job_retry_stopping = 0;
  if (hey_map_parallel_live == 0) hey_map_parallel_stopping = 0;
}

/* ---- v614a S3: Work-Stealing Micro-Batched Parallel Streams & Zero-Sleep Job Stages ---- */

static HeyValue hey_stream_build_entry(long seq, HeyValue val, long group, long window) {
  HeyJsonObject *obj = hey_json_object_new();
  hey_json_object_set_take(obj, "sequence", hey_int(seq));
  hey_json_object_set_take(obj, "value", val);
  hey_json_object_set_take(obj, "reorder_group", hey_int(group));
  hey_json_object_set_take(obj, "reorder_limit", hey_int(window));
  return hey_json_value_take(obj);
}

HeyValue *hey_llvm_streams_stage_parallel_value(HeyValue *entries_box, HeyValue *callable_box,
                                                HeyValue *kind_box, long workers, long ordered) {
  hey_turn_flush_sends();
  if (workers < 1) {
    hey_runtime_error("stream workers must be at least 1");
    return hey_llvm_nil_value();
  }
  if (!entries_box || entries_box->kind != HEY_ARRAY || !entries_box->as.array_value) {
    hey_runtime_error("Streams stage expects an Array of stream entries");
    return hey_llvm_nil_value();
  }
  if (!callable_box || callable_box->kind != HEY_CALLABLE || !callable_box->as.callable_value) {
    hey_runtime_error("Streams stage expects a callable");
    return hey_llvm_nil_value();
  }
  int stage_mode = 0; /* 0 = map, 1 = filter, 2 = each */
  if (kind_box && kind_box->kind == HEY_STRING) {
    if (hey_string_value_compare_cstr(kind_box, "filter") == 0) stage_mode = 1;
    else if (hey_string_value_compare_cstr(kind_box, "each") == 0) stage_mode = 2;
  }

  HeyJsonArray *in_arr = entries_box->as.array_value;
  size_t total = in_arr->count;
  if (total == 0) return hey_llvm_box_value(hey_json_empty_array());

  size_t eff_workers = (size_t)workers;
  if (eff_workers > HEY_MAP_PARALLEL_MAX_THREADS) eff_workers = HEY_MAP_PARALLEL_MAX_THREADS;
  size_t window = eff_workers * 64u;
  if (window < 4u) window = 4u;

  HeyJsonArray *out_arr = hey_json_array_new();
  hey_json_array_resize_storage(out_arr, total, HEY_ARRAY_REPR_BOXED);

  size_t offset = 0;
  long group = 0;
  while (offset < total) {
    size_t bcount = total - offset;
    if (bcount > window) bcount = window;
    size_t conc = eff_workers < bcount ? eff_workers : bcount;

    long *seqs = (long *)hey_xmalloc(sizeof(long) * bcount);
    HeyValue *orig_vals = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * bcount);
    for (size_t i = 0; i < bcount; i++) {
      int entry_rel = 0;
      HeyValue entry = hey_json_array_borrow_elem(in_arr, offset + i, &entry_rel);
      seqs[i] = entry.kind == HEY_JSON ? hey_json_long_field(entry, "sequence", (long)(offset + i)) : (long)(offset + i);
      HeyValue v = entry.kind == HEY_JSON ? hey_json_get_key_borrowed(&entry, "value") : hey_value_clone(entry);
      if (entry_rel) hey_value_release(entry);
      orig_vals[i] = v;
    }

    if (conc == 1u) {
      HeyValue local_fn = hey_value_copy_isolated(*callable_box);
      int failed = 0;
      HeyFailureKind fkind = HEY_FAILURE_NATIVE;
      char *freason = NULL;
      for (size_t i = 0; i < bcount; i++) {
        HeyValue res = hey_map_parallel_run_raw_item(&local_fn, hey_value_clone(orig_vals[i]), &failed, &fkind, &freason);
        if (failed) {
          hey_value_release(local_fn);
          for (size_t j = 0; j < bcount; j++) hey_value_release(orig_vals[j]);
          free(orig_vals);
          free(seqs);
          hey_json_array_release(out_arr);
          char msg[256];
          snprintf(msg, sizeof(msg), "%s", freason ? freason : "stream stage failed");
          free(freason);
          hey_runtime_fail(fkind, msg);
          return hey_llvm_nil_value();
        }
        if (stage_mode == 1) {
          int keep = (res.kind == HEY_BOOL && res.as.bool_value) || (res.kind != HEY_BOOL && res.kind != HEY_NIL);
          hey_value_release(res);
          if (keep) {
            hey_json_array_append_take(out_arr, hey_stream_build_entry(seqs[i], orig_vals[i], group, (long)window));
            orig_vals[i] = hey_nil();
          }
        } else if (stage_mode == 2) {
          hey_value_release(res);
          hey_json_array_append_take(out_arr, hey_stream_build_entry(seqs[i], orig_vals[i], group, (long)window));
          orig_vals[i] = hey_nil();
        } else {
          hey_json_array_append_take(out_arr, hey_stream_build_entry(seqs[i], res, group, (long)window));
        }
      }
      hey_value_release(local_fn);
      for (size_t j = 0; j < bcount; j++) hey_value_release(orig_vals[j]);
      free(orig_vals);
      free(seqs);
      offset += bcount;
      group++;
      continue;
    }

    HeyMapParallelBatch batch;
    memset(&batch, 0, sizeof(batch));
    batch.count = bcount;
    batch.fn_slots = conc;
    batch.raw_mode = 1;
    size_t csz = bcount / (conc * 4u);
    if (csz < 1u) csz = 1u;
    if (csz > 64u) csz = 64u;
    batch.chunk_size = csz;
    batch.inputs = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * bcount);
    batch.results = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * bcount);
    batch.fn_copies = (HeyValue *)hey_xmalloc(sizeof(HeyValue) * conc);
    batch.fn_in_use = (unsigned char *)calloc(conc, 1);
    if (!ordered) {
      batch.finish_order = (size_t *)hey_xmalloc(sizeof(size_t) * bcount);
    }
    for (size_t i = 0; i < bcount; i++) {
      batch.inputs[i] = hey_value_copy_isolated(orig_vals[i]);
      batch.results[i] = hey_nil();
    }
    for (size_t s = 0; s < conc; s++) {
      batch.fn_copies[s] = hey_value_copy_isolated(*callable_box);
    }
    HeyValue caller_fn = hey_value_copy_isolated(*callable_box);

    hey_worker_before_blocking();
    pthread_mutex_lock(&hey_map_parallel_mutex);
    /* Spawn conc worker threads so unordered skew stages with conc workers run all conc items concurrently without caller serialization. */
    hey_map_parallel_ensure_threads_locked(conc);
    HeyMapParallelBatch **tail = &hey_map_parallel_head;
    while (*tail) tail = &(*tail)->next;
    *tail = &batch;
    pthread_cond_broadcast(&hey_map_parallel_work_cond);

    while (batch.completed < bcount && !batch.has_failure) {
      if (ordered && batch.next_index < bcount) {
        size_t start = batch.next_index;
        size_t rem = bcount - start;
        size_t take = rem < batch.chunk_size ? rem : batch.chunk_size;
        batch.next_index = start + take;
        hey_map_parallel_exec_range(&batch, &caller_fn, start, start + take);
        if (batch.completed >= bcount || batch.has_failure) pthread_cond_broadcast(&hey_map_parallel_done_cond);
        continue;
      }
      pthread_cond_wait(&hey_map_parallel_done_cond, &hey_map_parallel_mutex);
    }
    /* Wait for any in-flight worker slots on this batch to finish before unlinking stack batch! */
    for (;;) {
      int any_busy = 0;
      for (size_t s = 0; s < conc; s++) {
        if (batch.fn_in_use[s]) { any_busy = 1; break; }
      }
      if (!any_busy) break;
      pthread_cond_wait(&hey_map_parallel_done_cond, &hey_map_parallel_mutex);
    }
    HeyMapParallelBatch **unlink_p = &hey_map_parallel_head;
    while (*unlink_p && *unlink_p != &batch) unlink_p = &(*unlink_p)->next;
    if (*unlink_p) *unlink_p = batch.next;
    pthread_mutex_unlock(&hey_map_parallel_mutex);

    hey_value_release(caller_fn);
    for (size_t s = 0; s < conc; s++) hey_value_release(batch.fn_copies[s]);
    for (size_t i = 0; i < bcount; i++) hey_value_release(batch.inputs[i]);

    if (batch.has_failure) {
      HeyFailureKind fk = batch.failure_kind;
      char msg[256];
      snprintf(msg, sizeof(msg), "%s", batch.failure_reason ? batch.failure_reason : "stream stage failed");
      free(batch.failure_reason);
      for (size_t i = 0; i < bcount; i++) {
        hey_value_release(batch.results[i]);
        hey_value_release(orig_vals[i]);
      }
      free(batch.inputs); free(batch.results); free(batch.fn_copies); free(batch.fn_in_use); free(batch.finish_order);
      free(orig_vals); free(seqs);
      hey_json_array_release(out_arr);
      hey_runtime_fail(fk, msg);
      return hey_llvm_nil_value();
    }

    size_t emit_n = ordered ? bcount : batch.finish_cursor;
    for (size_t k = 0; k < emit_n; k++) {
      size_t idx = ordered ? k : batch.finish_order[k];
      HeyValue res = hey_value_copy_isolated(batch.results[idx]);
      hey_value_release(batch.results[idx]);
      batch.results[idx] = hey_nil();
      if (stage_mode == 1) {
        int keep = (res.kind == HEY_BOOL && res.as.bool_value) || (res.kind != HEY_BOOL && res.kind != HEY_NIL);
        hey_value_release(res);
        if (keep) {
          hey_json_array_append_take(out_arr, hey_stream_build_entry(seqs[idx], orig_vals[idx], group, (long)window));
          orig_vals[idx] = hey_nil();
        }
      } else if (stage_mode == 2) {
        hey_value_release(res);
        hey_json_array_append_take(out_arr, hey_stream_build_entry(seqs[idx], orig_vals[idx], group, (long)window));
        orig_vals[idx] = hey_nil();
      } else {
        hey_json_array_append_take(out_arr, hey_stream_build_entry(seqs[idx], res, group, (long)window));
      }
    }
    for (size_t i = 0; i < bcount; i++) {
      hey_value_release(batch.results[i]);
      hey_value_release(orig_vals[i]);
    }
    free(batch.inputs); free(batch.results); free(batch.fn_copies); free(batch.fn_in_use); free(batch.finish_order);
    free(orig_vals); free(seqs);
    offset += bcount;
    group++;
  }
  return hey_llvm_box_value(hey_json_array_value_take(out_arr));
}

HeyValue *hey_llvm_jobs_enqueue_wait_value(HeyValue *job_box, HeyValue *payload_box, long timeout_ms) {
  HeyValue job_v = job_box ? *job_box : hey_nil();
  HeyValue pay_v = payload_box ? *payload_box : hey_nil();
  unsigned long long deadline = timeout_ms > 0 ? hey_now_ns() + (unsigned long long)timeout_ms * 1000000ULL : 0ULL;
  for (;;) {
    HeyValue receipt = hey_jobs_named_enqueue_builtin(hey_value_clone(job_v), hey_value_clone(pay_v));
    if (hey_json_bool_field(receipt, "accepted")) {
      return hey_llvm_box_value(receipt);
    }
    HeyValue status = hey_jobs_named_status_builtin(hey_value_clone(job_v));
    int stopped = hey_json_bool_field(status, "stopped");
    hey_value_release(status);
    if (stopped) {
      hey_value_release(receipt);
      hey_runtime_error("stream Job stopped while applying backpressure");
      return hey_llvm_nil_value();
    }
    if (deadline && hey_now_ns() >= deadline) {
      return hey_llvm_box_value(receipt);
    }
    hey_value_release(receipt);
    unsigned long jid = hey_named_job_id(hey_value_clone(job_v));
    HeyJobSlot *slot = hey_named_job_find(jid);
    if (slot) {
      hey_worker_before_blocking();
      struct timespec ts;
      hey_named_job_retry_timespec(200000ULL, &ts);
      pthread_mutex_lock(&slot->mutex);
      pthread_cond_timedwait(&slot->cond, &slot->mutex, &ts);
      pthread_mutex_unlock(&slot->mutex);
    } else {
      sched_yield();
    }
  }
}

HeyValue *hey_llvm_jobs_collect_unordered_value(HeyValue *job_box, HeyValue *receipts_box, long timeout_ms) {
  HeyValue job_v = job_box ? *job_box : hey_nil();
  if (!receipts_box || receipts_box->kind != HEY_ARRAY || !receipts_box->as.array_value) {
    return hey_llvm_box_value(hey_json_empty_array());
  }
  HeyJsonArray *in_r = receipts_box->as.array_value;
  size_t n = in_r->count;
  HeyJsonArray *out_arr = hey_json_array_new();
  if (n == 0) return hey_llvm_box_value(hey_json_array_value_take(out_arr));

  unsigned char *done = (unsigned char *)calloc(n, 1);
  size_t remaining = n;
  unsigned long long deadline = timeout_ms > 0 ? hey_now_ns() + (unsigned long long)timeout_ms * 1000000ULL : 0ULL;
  unsigned long jid = hey_named_job_id(hey_value_clone(job_v));
  HeyJobSlot *slot = hey_named_job_find(jid);

  while (remaining > 0) {
    size_t progressed = 0;
    for (size_t i = 0; i < n; i++) {
      if (done[i]) continue;
      HeyValue rcpt = hey_json_array_clone_elem(in_r, i);
      HeyValue outcome = hey_jobs_named_result_builtin(hey_value_clone(job_v), rcpt, hey_int(0));
      int ok = hey_json_bool_field(outcome, "ok");
      if (ok) {
        HeyJsonObject *item = hey_json_object_new();
        hey_json_object_set_take(item, "index", hey_int((long)i));
        hey_json_object_set_take(item, "outcome", outcome);
        hey_json_array_append_take(out_arr, hey_json_value_take(item));
        done[i] = 1;
        remaining--;
        progressed++;
      } else {
        HeyValue err_v = hey_json_get_key_borrowed(&outcome, "error");
        int is_timeout = err_v.kind == HEY_STRING && hey_string_value_compare_cstr(&err_v, "timeout") == 0;
        if (!is_timeout) {
          char *err_s = err_v.kind == HEY_STRING ? hey_value_to_owned_cstr(err_v) : hey_strdup("job stage failed");
          hey_value_release(err_v);
          hey_value_release(outcome);
          free(done);
          hey_json_array_release(out_arr);
          hey_runtime_error(err_s);
          free(err_s);
          return hey_llvm_nil_value();
        }
        hey_value_release(err_v);
        hey_value_release(outcome);
      }
    }
    if (remaining == 0) break;
    if (deadline && hey_now_ns() >= deadline) {
      free(done);
      hey_json_array_release(out_arr);
      hey_runtime_error("timeout");
      return hey_llvm_nil_value();
    }
    if (progressed == 0 && slot) {
      hey_worker_before_blocking();
      struct timespec ts;
      hey_named_job_retry_timespec(500000ULL, &ts);
      pthread_mutex_lock(&slot->mutex);
      pthread_cond_timedwait(&slot->cond, &slot->mutex, &ts);
      pthread_mutex_unlock(&slot->mutex);
    }
  }
  free(done);
  return hey_llvm_box_value(hey_json_array_value_take(out_arr));
}

/* ---- v614a D5: Horizontal Cluster Jobs PAL Bridge ---- */

static HeyValue hey_jobs_cluster_call(const char *op, HeyValue job_desc, HeyValue arg1, HeyValue arg2) {
  pthread_mutex_lock(&hey_jobs_cluster_mutex);
  if (!atomic_load_explicit(&hey_jobs_cluster_active, memory_order_relaxed) ||
      hey_jobs_cluster_hook_fn.kind != HEY_CALLABLE) {
    pthread_mutex_unlock(&hey_jobs_cluster_mutex);
    hey_value_release(job_desc);
    hey_value_release(arg1);
    hey_value_release(arg2);
    return hey_nil();
  }
  HeyValue fn_copy = hey_value_clone(hey_jobs_cluster_hook_fn);
  pthread_mutex_unlock(&hey_jobs_cluster_mutex);

  HeyRegionSuspend saved_region = hey_region_suspend_begin();
  HeyValue *argv[4] = {
    hey_llvm_box_value(hey_string(op)),
    hey_llvm_box_value(job_desc),
    hey_llvm_box_value(arg1),
    hey_llvm_box_value(arg2)
  };
  hey_jobs_cluster_bypass++;
  HeyValue *ret = hey_rt_callable_invoke_owned_argv(&fn_copy, argv, 4);
  hey_jobs_cluster_bypass--;
  hey_region_suspend_end(saved_region);
  hey_value_release(fn_copy);
  return hey_runtime_take_boxed_value(ret, hey_nil());
}

long hey_llvm_jobs_cluster_register_i64(HeyValue *hook_fn) {
  pthread_mutex_lock(&hey_jobs_cluster_mutex);
  hey_value_release(hey_jobs_cluster_hook_fn);
  hey_jobs_cluster_hook_fn = hey_nil();
  if (hook_fn && hook_fn->kind == HEY_CALLABLE) {
    HeyValue c = hey_value_copy_isolated(*hook_fn);
    hey_value_prepare_global_share(&c);
    hey_jobs_cluster_hook_fn = c;
    atomic_store_explicit(&hey_jobs_cluster_active, 1, memory_order_release);
  } else {
    atomic_store_explicit(&hey_jobs_cluster_active, 0, memory_order_release);
  }
  pthread_mutex_unlock(&hey_jobs_cluster_mutex);
  return 1;
}

HeyValue *hey_llvm_jobs_local_names_value(void) {
  HeyJsonArray *arr = hey_json_array_new();
  pthread_mutex_lock(&hey_named_jobs_mutex);
  for (HeyJobSlot *job = hey_named_jobs; job; job = job->next) {
    if (!__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) && !job->creating && job->name) {
      HeyJsonObject *info = hey_json_object_new();
      hey_json_object_set_take(info, "name", hey_string(job->name));
      hey_json_object_set_take(info, "retries", hey_int(job->max_retries));
      hey_json_object_set_take(info, "backoff_ms", hey_int(job->backoff_ms));
      hey_json_object_set_take(info, "max_backoff_ms", hey_int(job->max_backoff_ms));
      hey_json_array_append_take(arr, hey_json_value_take(info));
    }
  }
  pthread_mutex_unlock(&hey_named_jobs_mutex);
  return hey_llvm_box_value(hey_json_array_value_take(arr));
}

HeyValue *hey_llvm_jobs_exec_local_value(HeyValue *job_name, HeyValue *payload) {
  if (!job_name || job_name->kind != HEY_STRING) {
    return hey_llvm_box_value(hey_result_error_cstr("no_handler", "job name must be a string"));
  }
  HeyLlvmWorkerFn fn = NULL;
  pthread_mutex_lock(&hey_named_jobs_mutex);
  for (HeyJobSlot *job = hey_named_jobs; job; job = job->next) {
    if (!__atomic_load_n(&job->stopped, __ATOMIC_ACQUIRE) && !job->creating &&
        job->name && hey_string_value_compare_cstr(job_name, job->name) == 0) {
      fn = job->worker_llvm_fn;
      break;
    }
  }
  pthread_mutex_unlock(&hey_named_jobs_mutex);
  if (!fn) {
    return hey_llvm_box_value(hey_result_error_cstr("no_handler", "job handler not registered on this node"));
  }

  HeyValue *volatile arg_box = NULL;
  HeyRuntimeRecovery recovery;
  hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
  hey_runtime_recovery_push(&recovery);
  hey_runtime_error_silence_push();
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_error_silence_pop();
    hey_runtime_recovery_pop(&recovery, 1);
    if (arg_box) hey_llvm_release_value_ptr(arg_box);
    char *reason = hey_runtime_failure_reason();
    HeyValue err = hey_result_error_cstr("worker_failed", reason ? reason : "worker_failed");
    free(reason);
    return hey_llvm_box_value(err);
  }
  HeyValue cloned_pay = payload ? hey_value_copy_isolated(*payload) : hey_nil();
  arg_box = hey_llvm_box_value(cloned_pay);
  HeyValue *res_box = fn(arg_box);
  hey_llvm_release_value_ptr(arg_box);
  arg_box = NULL;
  HeyValue raw = hey_runtime_take_boxed_value(res_box, hey_nil());
  hey_runtime_error_silence_pop();
  hey_runtime_recovery_pop(&recovery, 0);
  if (hey_object_kind_is(raw, "result")) {
    return hey_llvm_box_value(raw);
  }
  return hey_llvm_box_value(hey_result_ok_take(raw));
}

