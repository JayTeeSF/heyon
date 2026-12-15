/* The worker-pool scaler's default policy, tested as the pure function it is: no runtime start, no actor, no
 * clock. This unit includes the runtime bundle so it can reach the static policy and build a pool by hand.
 *   policy   table-driven contexts, each with the expected desired count, final reason, every rule that fired
 *            and the grow / retire verdicts; each rule and each boundary (latency target, tie between latency
 *            and backlog, Little's law rounding, climb ceiling, min, max, cooldown edge, idle edge).
 *   climb    the 5% marginal-throughput test at, just under and just over its threshold.
 *   same     the split against a word-for-word copy of the function it replaced, over generated pool states:
 *            the same desired_workers, the same decision to spawn, the same decision to retire.
 *   ring     the decision ring: absent until enabled, coalesces a repeated decision, overwrites the oldest,
 *            replays to the same decisions, and is the only new status field. */
#include "hey_runtime_bundle.c"

/* The compiler-node readers live in another object; nothing here reaches them. */
long hey_compiler_node_logical_field_id_cstr(const char *field) { (void)field; abort(); }
HeyJsonPair *hey_generated_node_pair_for_field_id(HeyJsonObject *object, long field_id) { (void)object; (void)field_id; abort(); }
HeyValue hey_compiler_node_read_index_borrowed_builtin(HeyValue node, HeyValue field_id) { (void)node; (void)field_id; abort(); }

static int failures = 0;
#define CHECK(condition, ...) do { if (!(condition)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

#define MS 1000000ULL
#define BIT(reason) (1u << (reason))

/* A pool two workers wide with nothing waiting, one item running, and no scale event yet. */
static HeyScaleContext base_context(void) {
  HeyScaleContext c;
  memset(&c, 0, sizeof(c));
  c.now_ns = 1000 * MS;
  c.workers = 2;
  c.min_workers = 1;
  c.max_workers = 8;
  c.active = 1;
  c.latency_target_ns = 1 * MS;
  c.scale_interval_ns = 1 * MS;
  c.scale_down_idle_ns = 100 * MS;
  return c;
}

static HeyScaleContext waiting_context(unsigned long long oldest_ns, long queued) {
  HeyScaleContext c = base_context();
  c.has_waiting = 1;
  c.queued = queued;
  c.oldest_wait_ns = oldest_ns;
  c.codel_interval_ns = c.scale_interval_ns;
  c.codel_breach_set = 1;
  c.codel_breach_since_ns = c.now_ns - c.scale_interval_ns;
  return c;
}

static HeyScaleContext idle_context(long workers, unsigned long long idle_for_ns) {
  HeyScaleContext c = base_context();
  c.workers = workers;
  c.active = 0;
  c.idle_since_set = 1;
  c.idle_since_ns = c.now_ns - idle_for_ns;
  return c;
}

static void expect(const char *name, HeyScaleContext c, long desired, int reason, unsigned fired, int grow, int retire) {
  HeyScaleContext before = c;
  HeyScaleDecision d = hey_scale_default_policy(&c);
  CHECK(memcmp(&before, &c, sizeof(c)) == 0, "%s: the policy wrote to its context", name);
  CHECK(d.desired_workers == desired, "%s: desired %ld, expected %ld", name, d.desired_workers, desired);
  CHECK(d.reason == reason, "%s: reason %d, expected %d", name, d.reason, reason);
  CHECK(d.fired == fired, "%s: fired 0x%x, expected 0x%x", name, d.fired, fired);
  CHECK(d.grow == grow, "%s: grow %d, expected %d", name, d.grow, grow);
  CHECK(d.retire == retire, "%s: retire %d, expected %d", name, d.retire, retire);
}

static int test_policy(void) {
  HeyScaleContext c;

  expect("busy, nothing waiting", base_context(), 2, HEY_SCALE_NO_CHANGE, 0, 0, 0);
  expect("waiting just under the latency target", waiting_context(1 * MS - 1, 1), 2, HEY_SCALE_NO_CHANGE, 0, 0, 0);

  /* At the target: latency pressure 1 + 1 = 2; one queued over two workers gives backlog pressure 1. */
  expect("waiting exactly at the latency target", waiting_context(1 * MS, 1), 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  expect("latency three targets old", waiting_context(3 * MS, 1), 6, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  /* Ten queued over two workers: backlog pressure 6 beats latency pressure 2; 2 + 6 = 8 is the maximum itself, not a clamp. */
  expect("backlog outweighs latency", waiting_context(1 * MS, 10), 8, HEY_SCALE_BACKLOG_GROWTH, BIT(HEY_SCALE_BACKLOG_GROWTH), 1, 0);
  /* Two queued over two workers: both pressures are 2, and a tie is the backlog's. */
  expect("latency and backlog tie", waiting_context(1 * MS, 2), 4, HEY_SCALE_BACKLOG_GROWTH, BIT(HEY_SCALE_BACKLOG_GROWTH), 1, 0);
  c = waiting_context(1 * MS, 3);
  c.workers = 0;
  c.min_workers = 0;
  expect("no workers counts as one for the backlog", c, 4, HEY_SCALE_BACKLOG_GROWTH, BIT(HEY_SCALE_BACKLOG_GROWTH), 1, 0);

  /* Little's law: arrival rate x service time. */
  c = waiting_context(1 * MS, 1);
  c.max_workers = 16;
  c.service_ns = 10 * MS;
  c.arrival_per_s = 1000.0;
  expect("Little's law asks for more than the growth", c, 10, HEY_SCALE_LITTLE_BOUND, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_LITTLE_BOUND), 1, 0);
  c.arrival_per_s = 950.0;
  expect("Little's law rounds a fraction up", c, 10, HEY_SCALE_LITTLE_BOUND, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_LITTLE_BOUND), 1, 0);
  c.arrival_per_s = 400.0;
  expect("Little's law equal to the growth changes nothing", c, 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c.arrival_per_s = 500.0;
  expect("Little's law one above the growth", c, 5, HEY_SCALE_LITTLE_BOUND, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_LITTLE_BOUND), 1, 0);
  c.service_ns = 0;
  expect("Little's law without a measured service time", c, 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c.service_ns = 10 * MS;
  c.arrival_per_s = 0.0;
  expect("Little's law without a measured arrival rate", c, 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c.arrival_per_s = 1000.0;
  c.has_waiting = 0;
  c.queued = 0;
  expect("Little's law is not consulted with nothing waiting", c, 2, HEY_SCALE_NO_CHANGE, 0, 0, 0);

  /* The climb ceiling: where an added worker stopped paying. */
  c = waiting_context(1 * MS, 1);
  c.climb_ceiling = 3;
  expect("ceiling below the growth", c, 3, HEY_SCALE_CLIMB_CEILING, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_CLIMB_CEILING), 1, 0);
  c.climb_ceiling = 4;
  expect("ceiling equal to the growth", c, 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c.climb_ceiling = 2;
  expect("ceiling at the current size stops the climb", c, 2, HEY_SCALE_CLIMB_CEILING, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_CLIMB_CEILING), 0, 0);
  c.climb_ceiling = 3;
  c.service_ns = 10 * MS;
  c.arrival_per_s = 1000.0;
  expect("ceiling caps Little's law too", c, 3, HEY_SCALE_CLIMB_CEILING, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_LITTLE_BOUND) | BIT(HEY_SCALE_CLIMB_CEILING), 1, 0);

  /* Maximum. */
  expect("growth past the maximum", waiting_context(9 * MS, 1), 8, HEY_SCALE_MAX_CLAMP, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_MAX_CLAMP), 1, 0);
  expect("growth to exactly the maximum", waiting_context(5 * MS, 1), 8, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c = waiting_context(9 * MS, 1);
  c.workers = 8;
  expect("already at the maximum", c, 8, HEY_SCALE_MAX_CLAMP, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_MAX_CLAMP), 0, 0);

  /* Minimum. */
  c = base_context();
  c.workers = 1;
  c.min_workers = 2;
  expect("below the minimum while busy", c, 2, HEY_SCALE_MIN_CLAMP, BIT(HEY_SCALE_MIN_CLAMP), 1, 0);
  c.active = 0;
  expect("below the minimum while idle", c, 2, HEY_SCALE_MIN_CLAMP, BIT(HEY_SCALE_MIN_CLAMP), 1, 0);
  expect("idle at the minimum", idle_context(1, 500 * MS), 1, HEY_SCALE_NO_CHANGE, 0, 0, 0);

  /* Shrinking: idle long enough, then one worker per interval. */
  expect("idle long enough", idle_context(3, 100 * MS), 1, HEY_SCALE_SHRINK, BIT(HEY_SCALE_SHRINK), 0, 1);
  expect("idle one nanosecond short", idle_context(3, 100 * MS - 1), 1, HEY_SCALE_IDLE_HOLD, BIT(HEY_SCALE_SHRINK) | BIT(HEY_SCALE_IDLE_HOLD), 0, 0);
  c = idle_context(3, 0);
  c.idle_since_set = 0;
  c.idle_since_ns = 0;
  expect("idle, not yet stamped", c, 1, HEY_SCALE_IDLE_HOLD, BIT(HEY_SCALE_SHRINK) | BIT(HEY_SCALE_IDLE_HOLD), 0, 0);
  c = idle_context(3, 100 * MS);
  c.idle_since_ns = c.now_ns + 1;
  expect("idle stamp ahead of the clock", c, 1, HEY_SCALE_IDLE_HOLD, BIT(HEY_SCALE_SHRINK) | BIT(HEY_SCALE_IDLE_HOLD), 0, 0);
  c = idle_context(3, 500 * MS);
  c.last_scale_ns = c.now_ns - 1 * MS;
  expect("shrink exactly at the cooldown", c, 1, HEY_SCALE_SHRINK, BIT(HEY_SCALE_SHRINK), 0, 1);
  c.last_scale_ns = c.now_ns - 1 * MS + 1;
  expect("shrink one nanosecond inside the cooldown", c, 1, HEY_SCALE_COOLDOWN_HOLD, BIT(HEY_SCALE_SHRINK) | BIT(HEY_SCALE_COOLDOWN_HOLD), 0, 0);
  c = idle_context(3, 500 * MS);
  c.queued = 1;
  expect("idle workers but a queued count", c, 1, HEY_SCALE_SHRINK, BIT(HEY_SCALE_SHRINK), 0, 0);

  /* Cooldown on the way up. */
  c = waiting_context(1 * MS, 1);
  c.last_scale_ns = c.now_ns - 1 * MS;
  expect("grow exactly at the cooldown", c, 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c.last_scale_ns = c.now_ns - 1 * MS + 1;
  expect("grow one nanosecond inside the cooldown", c, 4, HEY_SCALE_COOLDOWN_HOLD, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_COOLDOWN_HOLD), 0, 0);
  c.last_scale_ns = c.now_ns + 1;
  expect("last scale ahead of the clock", c, 4, HEY_SCALE_COOLDOWN_HOLD, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_COOLDOWN_HOLD), 0, 0);
  c = base_context();
  c.last_scale_ns = c.now_ns;
  expect("cooldown is not a reason when nothing would change", c, 2, HEY_SCALE_NO_CHANGE, 0, 0, 0);

  /* CoDel sustained-interval minimum (L-ACT-25). */
  c = waiting_context(1 * MS, 1);
  c.codel_interval_ns = 10 * MS;
  c.codel_breach_set = 0;
  expect("CoDel hold before breach starts", c, 2, HEY_SCALE_CODEL_HOLD, BIT(HEY_SCALE_CODEL_HOLD), 0, 0);
  c.codel_breach_set = 1;
  c.codel_breach_since_ns = c.now_ns - (10 * MS - 1);
  expect("CoDel hold one nanosecond short of interval", c, 2, HEY_SCALE_CODEL_HOLD, BIT(HEY_SCALE_CODEL_HOLD), 0, 0);
  c.codel_breach_since_ns = c.now_ns - 10 * MS;
  expect("CoDel grows once breach spans full interval", c, 4, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);

  /* Hog / CPU saturation progress gating (L-ACT-25). */
  c = waiting_context(2 * MS, 2);
  c.active = 2;
  c.window_span_ns = 10 * MS;
  c.delta_completed = 0;
  expect("hog stall holds growth when delta_completed == 0 over full interval", c, 2, HEY_SCALE_HOG_HOLD, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_HOG_HOLD), 0, 0);
  c.delta_completed = 1;
  expect("hog stall clears when a completion occurs", c, 5, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);
  c = waiting_context(2 * MS, 4);
  c.workers = 4;
  c.active = 4;
  c.host_cpus = 4;
  c.throughput_improved = 0;
  expect("CPU saturation holds growth when active >= host_cpus without gain", c, 4, HEY_SCALE_CPU_HOLD, BIT(HEY_SCALE_LATENCY_GROWTH) | BIT(HEY_SCALE_CPU_HOLD), 0, 0);
  c.throughput_improved = 1;
  expect("CPU saturation allows growth when throughput improves", c, 7, HEY_SCALE_LATENCY_GROWTH, BIT(HEY_SCALE_LATENCY_GROWTH), 1, 0);

  /* Rolling-max scale-down stabilization window (L-ACT-25). */
  c = idle_context(4, 10 * MS);
  c.rolling_peak_demand = 4;
  expect("rolling-max holds workers at recent peak while momentarily idle", c, 4, HEY_SCALE_IDLE_HOLD, BIT(HEY_SCALE_IDLE_HOLD), 0, 0);
  c = base_context();
  c.workers = 6;
  c.active = 2;
  c.queued = 0;
  c.rolling_peak_demand = 2;
  c.rolling_window_ready = 1;
  expect("rolling-max steps down surplus workers toward recent peak demand", c, 2, HEY_SCALE_SHRINK, BIT(HEY_SCALE_SHRINK), 0, 1);
  return failures == 0;
}

static int test_climb(void) {
  double from = 100.0;
  double threshold = from * HEY_SCALE_CLIMB_GAIN;
  CHECK(!hey_scale_climb_stalled(threshold, from), "throughput exactly at the gain threshold counts as helping");
  CHECK(hey_scale_climb_stalled(nextafter(threshold, 0.0), from), "throughput just under the threshold is a stall");
  CHECK(!hey_scale_climb_stalled(nextafter(threshold, 1e9), from), "throughput just over the threshold counts as helping");
  CHECK(!hey_scale_climb_stalled(105.0, 100.0), "105.0 against 100.0 is exactly 5%% and counts as helping");
  CHECK(hey_scale_climb_stalled(104.999, 100.0), "104.999 against 100.0 is a stall");
  CHECK(!hey_scale_climb_stalled(210.0, 200.0), "210.0 against 200.0 counts as helping");
  CHECK(hey_scale_climb_stalled(100.0, 100.0), "no gain is a stall");
  return failures == 0;
}

/* ---- the function before the split, word for word, over a pool; and its two callers' conditions ---- */
static int reference_scale_allowed_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool || pool->last_scale_ns == 0) return 1;
  return now >= pool->last_scale_ns && now - pool->last_scale_ns >= pool->scale_interval_ns;
}

static void reference_update_desired_locked(HeyStatelessWorkerPool *pool, unsigned long long now) {
  if (!pool) return;
  if (!pool->adaptive) {
    pool->desired_workers = pool->worker_count;
    return;
  }
  hey_stateless_worker_window_locked(pool, now);
  hey_stateless_worker_codel_update_locked(pool, now);
  hey_stateless_worker_demand_record_locked(pool, now, pool->active + pool->queued);
  unsigned long long codel_interval = pool->codel_interval_ns > 0 ? pool->codel_interval_ns : pool->scale_interval_ns;
  long rolling_peak = hey_stateless_worker_rolling_peak_locked(pool, now);
  unsigned long long ref_ns = pool->last_scale_up_ns > pool->created_ns ? pool->last_scale_up_ns : pool->created_ns;
  int rolling_ready = (pool->created_ns_set || pool->last_scale_up_ns > 0) &&
                      pool->scale_down_idle_ns > 0 &&
                      now >= ref_ns && (now - ref_ns) >= pool->scale_down_idle_ns;
  long desired = pool->worker_count;
  if (pool->head) {
    unsigned long long oldest = hey_stateless_worker_oldest_wait_locked(pool, now);
    if (oldest >= pool->latency_target_ns) {
      int codel_sustained = codel_interval == 0 ||
                            (pool->codel_breach_set && now >= pool->codel_breach_since_ns &&
                             (now - pool->codel_breach_since_ns) >= codel_interval);
      if (codel_sustained) {
        long current = pool->worker_count > 0 ? pool->worker_count : 1;
        long latency_pressure = 1 + (long)(oldest / pool->latency_target_ns);
        long backlog_pressure = 1 + (pool->queued / current);
        long growth = latency_pressure > backlog_pressure ? latency_pressure : backlog_pressure;
        desired = pool->worker_count + growth;
        /* Little's law: keeping up needs about arrival rate x service time workers busy at once. */
        if (pool->service_ns > 0 && pool->arrival_per_s > 0) {
          double needed = pool->arrival_per_s * (double)pool->service_ns / 1e9;
          long little = (long)needed + (needed > (double)(long)needed ? 1 : 0);
          if (little > desired) desired = little;
        }
        if (pool->climb_ceiling > 0 && desired > pool->climb_ceiling) desired = pool->climb_ceiling;
        int hog_stalled = pool->active > 0 && pool->last_window_span_ns > 0 &&
                          pool->last_window_span_ns >= codel_interval && pool->last_window_completed == 0;
        int cpu_saturated = pool->host_cpus > 0 && pool->active >= pool->host_cpus && !pool->throughput_improved;
        if (desired > pool->worker_count && (hog_stalled || cpu_saturated)) desired = pool->worker_count;
      }
    }
  } else if (pool->active == 0) {
    long target = pool->min_workers;
    if (rolling_peak > target) target = rolling_peak;
    if (target < desired) desired = target;
  } else if (rolling_ready) {
    long target = pool->min_workers;
    long peak = rolling_peak > pool->active ? rolling_peak : pool->active;
    if (peak > target) target = peak;
    if (target < desired) desired = target;
  }
  if (desired < pool->min_workers) desired = pool->min_workers;
  if (desired > pool->max_workers) desired = pool->max_workers;
  pool->desired_workers = desired;
}

static int reference_would_spawn(HeyStatelessWorkerPool *pool, unsigned long long now) {
  reference_update_desired_locked(pool, now);
  if (!pool || !pool->adaptive || pool->desired_workers <= pool->worker_count || !reference_scale_allowed_locked(pool, now)) return 0;
  return 1;
}

/* 0: no retirement; 1: stamps idle_since and waits; 2: retires one. */
static int reference_would_retire(HeyStatelessWorkerPool *pool, unsigned long long now) {
  reference_update_desired_locked(pool, now);
  if (!pool || !pool->adaptive || pool->queued != 0 || pool->worker_count <= pool->min_workers) return 0;
  if (pool->active == 0 && !pool->idle_since_set) return 1;
  if (pool->worker_count <= pool->desired_workers) return 0;
  unsigned long long ref_ns = pool->last_scale_up_ns > pool->created_ns ? pool->last_scale_up_ns : pool->created_ns;
  int rolling_ready = (pool->created_ns_set || pool->last_scale_up_ns > 0) &&
                      pool->scale_down_idle_ns > 0 &&
                      now >= ref_ns && (now - ref_ns) >= pool->scale_down_idle_ns;
  long rolling_peak = hey_stateless_worker_rolling_peak_locked(pool, now);
  if (pool->active == 0) {
    if (now < pool->idle_since_ns || now - pool->idle_since_ns < pool->scale_down_idle_ns) {
      if (!(rolling_ready && rolling_peak > 0)) return 0;
    }
  } else {
    if (!rolling_ready) return 0;
  }
  if (!reference_scale_allowed_locked(pool, now)) return 0;
  return 2;
}

static unsigned long long rng_state = 0x9e3779b97f4a7c15ULL;
static unsigned long long rng(void) {
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 7;
  rng_state ^= rng_state << 17;
  return rng_state;
}
static unsigned long long pick(unsigned long long below) { return below ? rng() % below : 0; }

static int test_same(void) {
  static const unsigned long long targets[] = { 1, 1000, 1 * MS, 3 * MS, 50 * MS };
  static const unsigned long long times[] = { 0, 1, 1 * MS - 1, 1 * MS, 1 * MS + 1, 5 * MS, 10 * MS, 100 * MS - 1, 100 * MS, 500 * MS, 1000 * MS };
  long differences = 0, grows = 0, retires = 0, stamps = 0, holds = 0;
  const long rounds = 400000;
  for (long round = 0; round < rounds; round++) {
    HeyStatelessWorkerPool pool;
    HeyWorkerTask task;
    memset(&pool, 0, sizeof(pool));
    memset(&task, 0, sizeof(task));
    unsigned long long now = times[pick(11)] + (pick(4) == 0 ? pick(2000 * MS) : 0);
    pool.adaptive = pick(16) != 0;
    pool.min_workers = (long)pick(4);
    pool.max_workers = pool.min_workers + (long)pick(9);
    pool.worker_count = pick(8) == 0 ? (long)pick(14) : pool.min_workers + (long)pick((unsigned long long)(pool.max_workers - pool.min_workers + 1));
    pool.latency_target_ns = targets[pick(5)];
    pool.scale_interval_ns = times[1 + pick(6)];
    pool.scale_down_idle_ns = times[4 + pick(6)];
    pool.active = pick(3) == 0 ? (long)pick(5) : 0;
    if (pick(2)) {
      pool.head = &task;
      pool.queued = pick(10) == 0 ? 0 : 1 + (long)pick(40);
      task.enqueued_ns = pick(3) == 0 ? now + pick(3) : (times[pick(11)] <= now ? now - times[pick(11)] % (now + 1) : 0);
    } else {
      pool.queued = pick(10) == 0 ? (long)pick(3) : 0;
    }
    pool.service_ns = pick(2) ? pick(40 * MS) : 0;
    pool.arrival_per_s = pick(2) ? (double)pick(4000) / 3.0 : 0.0;
    pool.throughput_per_s = pick(2) ? (double)pick(4000) / 7.0 : 0.0;
    pool.climb_ceiling = pick(3) == 0 ? (long)pick(10) : 0;
    pool.climb_hold_until_ns = pick(2) ? now + pick(600 * MS) : pick(now + 1);
    pool.climb_from_workers = pick(4) == 0 ? (long)pick(6) : 0;
    pool.climb_from_throughput = (double)pick(3000) / 11.0;
    pool.last_scale_ns = pick(3) == 0 ? 0 : (pick(6) == 0 ? now + pick(5) : now - times[pick(11)] % (now + 1));
    pool.idle_since_set = (int)pick(2);
    pool.idle_since_ns = pick(6) == 0 ? now + pick(5) : now - times[pick(11)] % (now + 1);
    pool.window_start_ns = pick(3) == 0 ? 0 : now - times[pick(11)] % (now + 1);
    pool.window_start_set = pool.window_start_ns > 0 ? 1 : (int)pick(2);
    pool.enqueued = 1000 + pick(500);
    pool.completed = 900 + pick(100);
    pool.window_enqueued = pool.enqueued - pick(300);
    pool.window_completed = pool.completed - pick(300);
    pool.codel_interval_ns = pool.scale_interval_ns;
    pool.codel_breach_set = (int)pick(2);
    pool.codel_breach_since_ns = pick(6) == 0 ? now + pick(5) : now - times[pick(11)] % (now + 1);
    pool.last_window_span_ns = pick(3) == 0 ? times[pick(11)] : 0;
    pool.last_window_completed = pick(2) ? pick(10) : 0;
    pool.host_cpus = pick(3) == 0 ? 1 + (long)pick(4) : 0;
    pool.throughput_improved = (int)pick(2);
    pool.created_ns_set = (int)pick(2);
    pool.created_ns = pick(6) == 0 ? now + pick(5) : now - times[pick(11)] % (now + 1);
    pool.last_scale_up_ns = pick(3) == 0 ? 0 : now - times[pick(11)] % (now + 1);

    HeyStatelessWorkerPool reference = pool, split = pool;
    reference_update_desired_locked(&reference, now);
    HeyScaleDecision decision = hey_stateless_worker_update_desired_locked(&split, now);
    if (memcmp(&reference, &split, sizeof(pool)) != 0) {
      if (differences++ < 5) CHECK(0, "round %ld: pool state differs after update (desired %ld against %ld)", round, split.desired_workers, reference.desired_workers);
      continue;
    }
    if (pool.adaptive && decision.desired_workers != reference.desired_workers) {
      if (differences++ < 5) CHECK(0, "round %ld: decision desired %ld, pool desired %ld", round, decision.desired_workers, reference.desired_workers);
    }
    reference = pool;
    int spawn = reference_would_spawn(&reference, now);
    int split_spawn = pool.adaptive && decision.grow;
    if (spawn != split_spawn) {
      if (differences++ < 5) CHECK(0, "round %ld: spawn %d against %d", round, split_spawn, spawn);
    }
    reference = pool;
    int retire = reference_would_retire(&reference, now);
    /* The caller keeps its own guard (nothing queued, above the minimum) and its idle stamp. */
    int guard = pool.adaptive && pool.queued == 0 && pool.worker_count > pool.min_workers;
    int split_retire = !guard ? 0 : (pool.active == 0 && !pool.idle_since_set ? 1 : (decision.retire ? 2 : 0));
    if (retire != split_retire) {
      if (differences++ < 5) CHECK(0, "round %ld: retire %d against %d", round, split_retire, retire);
    }
    if (spawn) grows++;
    if (retire == 2) retires++;
    if (retire == 1) stamps++;
    if (pool.adaptive && (decision.fired & (BIT(HEY_SCALE_COOLDOWN_HOLD) | BIT(HEY_SCALE_IDLE_HOLD)))) holds++;
  }
  CHECK(differences == 0, "%ld of %ld generated pool states differ from the function before the split", differences, rounds);
  /* The generator must reach every outcome, or agreement means little. */
  CHECK(grows > 1000 && retires > 1000 && stamps > 1000 && holds > 1000, "generator coverage: grows %ld retires %ld stamps %ld holds %ld", grows, retires, stamps, holds);
  printf("same: %ld pool states, 0 differences (grows %ld, retires %ld, idle stamps %ld, holds %ld)\n", rounds, grows, retires, stamps, holds);
  return failures == 0;
}

/* ---- the decision ring, on a pool built by hand: no actor is started, so the script plays the callers ---- */
static HeyStatelessWorkerPool ring_pool_storage;
static HeyWorkerTask ring_task;

static HeyStatelessWorkerPool *ring_pool(void) {
  HeyStatelessWorkerPool *pool = &ring_pool_storage;
  memset(pool, 0, sizeof(*pool));
  memset(&ring_task, 0, sizeof(ring_task));
  pthread_mutex_init(&pool->mutex, NULL);
  pool->id = 4242;
  pool->name = "RingPool";
  pool->adaptive = 1;
  pool->min_workers = 1;
  pool->max_workers = 4;
  pool->worker_count = 1;
  pool->desired_workers = 1;
  pool->capacity = 16;
  pool->latency_target_ns = 1 * MS;
  pool->scale_interval_ns = 1 * MS;
  pool->scale_down_idle_ns = 100 * MS;
  return pool;
}

static char *status_text(HeyStatelessWorkerPool *pool) {
  HeyValue text = hey_json_stringify(hey_workers_status_builtin(hey_stateless_worker_descriptor(pool)));
  char *copy = strdup(hey_string_value_data(&text));
  hey_value_release(text);
  return copy;
}

static void expect_record(const HeyScaleDecisionLog *log, long position, unsigned long long sequence, unsigned long long clock_ns,
                          long workers, long desired, int reason, int grow, int retire, unsigned long long repeats) {
  long first = (log->next + log->capacity - log->count) % log->capacity;
  const HeyScaleDecisionRecord *record = &log->records[(first + position) % log->capacity];
  CHECK(record->sequence == sequence, "record %ld: sequence %llu, expected %llu", position, record->sequence, sequence);
  CHECK(record->context.now_ns == clock_ns, "record %ld: clock %llu, expected %llu", position, record->context.now_ns, clock_ns);
  CHECK(record->context.workers == workers, "record %ld: workers %ld, expected %ld", position, record->context.workers, workers);
  CHECK(record->decision.desired_workers == desired, "record %ld: desired %ld, expected %ld", position, record->decision.desired_workers, desired);
  CHECK(record->decision.reason == reason, "record %ld: reason %s, expected %s", position, hey_scale_reason_name(record->decision.reason), hey_scale_reason_name(reason));
  CHECK(record->decision.grow == grow && record->decision.retire == retire, "record %ld: grow %d retire %d, expected %d %d", position, record->decision.grow, record->decision.retire, grow, retire);
  CHECK(record->repeats == repeats, "record %ld: repeats %llu, expected %llu", position, record->repeats, repeats);
  /* Replay: the logged context alone gives the logged decision. */
  HeyScaleDecision replayed = hey_scale_default_policy(&record->context);
  CHECK(replayed.desired_workers == record->decision.desired_workers && replayed.reason == record->decision.reason &&
        replayed.fired == record->decision.fired && replayed.grow == record->decision.grow && replayed.retire == record->decision.retire,
        "record %ld does not replay to its own decision", position);
}

static int test_ring(void) {
  HeyStatelessWorkerPool *pool = ring_pool();
  hey_value_release(hey_jobs_test_clock_set_builtin(hey_int(0)));
  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  pool->next = hey_stateless_worker_pools;
  hey_stateless_worker_pools = pool;
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);

  /* Off: no ring, and status has no scale_decisions field. One item runs, so status neither starts nor retires a worker. */
  pool->active = 1;
  char *off = status_text(pool);
  CHECK(pool->decision_log == NULL, "a pool keeps no ring until it is enabled");
  CHECK(strstr(off, "scale_decisions") == NULL, "status names scale_decisions with the ring off: %s", off);
  size_t off_length = strlen(off);
  CHECK(off_length > 2 && strcmp(off + off_length - 15, "\"closed\":false}") == 0, "status with the ring off no longer ends at closed: %s", off);

  /* On: the same pool, the same status bytes, then the one added field. */
  hey_stateless_worker_decision_log_enable(pool, 4);
  HeyScaleDecisionLog *log = pool->decision_log;
  CHECK(log != NULL && log->capacity == 4 && log->count == 0, "enabling creates an empty ring of the asked size");
  hey_stateless_worker_decision_log_enable(pool, 9);
  CHECK(pool->decision_log == log && log->capacity == 4, "a pool keeps its first ring");
  char *on = status_text(pool);
  const char *added = ",\"scale_decisions\":[{\"sequence\":1,\"clock_ns\":0,\"workers\":1,\"min_workers\":1,\"max_workers\":4,\"queued\":0,\"active\":1,"
                      "\"waiting\":false,\"queue_latency_ns\":0,\"latency_target_ns\":1000000,\"service_ns\":0,\"arrival_per_s\":0.0,\"throughput_per_s\":0.0,"
                      "\"scaling_ceiling\":0,\"scale_interval_ns\":1000000,\"last_scale_ns\":0,\"scale_down_idle_ns\":100000000,\"idle_since_ns\":0,"
                      "\"idle_since_set\":false,\"desired_workers\":1,\"reason\":\"none\",\"fired\":[],\"grow\":false,\"retire\":false,\"repeats\":1,\"last_clock_ns\":0}]}";
  CHECK(strncmp(on, off, off_length - 1) == 0, "enabling the ring changed an existing status field:\n off %s\n  on %s", off, on);
  CHECK(strcmp(on + off_length - 1, added) == 0, "the added status field is not the expected one:\n got %s\nwant %s", on + off_length - 1, added);
  free(off);
  free(on);

  /* Four items arrive at clock 0 and one starts: nothing is late yet, so the decision is the one status just
   * logged (same size, no change) and the three evaluations are counted on that record. */
  pthread_mutex_lock(&pool->mutex);
  pool->head = &ring_task;
  pool->queued = 3;
  for (int i = 0; i < 3; i++) hey_stateless_worker_update_desired_locked(pool, 0);
  CHECK(log->count == 1 && log->records[0].repeats == 4 && log->records[0].last_now_ns == 0, "the unchanged decision is counted, not recorded again: count %ld repeats %llu", log->count, log->records[0].repeats);
  /* 5 ms: the head is five targets old. Grow; the caller starts a worker; the next look is inside the cooldown. */
  HeyScaleDecision decision = hey_stateless_worker_update_desired_locked(pool, 5 * MS);
  CHECK(decision.grow, "the 5 ms decision grows");
  pool->worker_count = 2;
  pool->last_scale_ns = 5 * MS;
  pool->window_start_ns = 5 * MS;
  pool->window_start_set = 1;
  hey_stateless_worker_update_desired_locked(pool, 5 * MS);
  hey_stateless_worker_update_desired_locked(pool, 5 * MS);
  /* 10 ms: grow again, then cooldown again. */
  decision = hey_stateless_worker_update_desired_locked(pool, 10 * MS);
  CHECK(decision.grow, "the 10 ms decision grows");
  pool->worker_count = 3;
  pool->last_scale_ns = 10 * MS;
  hey_stateless_worker_update_desired_locked(pool, 10 * MS);
  CHECK(log->count == 4 && log->total == 5, "five records written into four slots: count %ld total %llu", log->count, log->total);
  expect_record(log, 0, 2, 5 * MS, 1, 4, HEY_SCALE_MAX_CLAMP, 1, 0, 0);
  expect_record(log, 1, 3, 5 * MS, 2, 4, HEY_SCALE_COOLDOWN_HOLD, 0, 0, 1);
  expect_record(log, 2, 4, 10 * MS, 2, 4, HEY_SCALE_MAX_CLAMP, 1, 0, 0);
  expect_record(log, 3, 5, 10 * MS, 3, 4, HEY_SCALE_COOLDOWN_HOLD, 0, 0, 0);
  /* The queue drains at 10 ms; 200 ms later a worker retires, and the next look waits out the idle period. */
  pool->head = NULL;
  pool->queued = 0;
  pool->active = 0;
  pool->idle_since_set = 1;
  pool->idle_since_ns = 10 * MS;
  decision = hey_stateless_worker_update_desired_locked(pool, 210 * MS);
  CHECK(decision.retire, "the 210 ms decision retires");
  pool->worker_count = 2;
  pool->last_scale_ns = 210 * MS;
  pool->idle_since_ns = 210 * MS;
  hey_stateless_worker_update_desired_locked(pool, 210 * MS);
  pthread_mutex_unlock(&pool->mutex);
  CHECK(pool->decision_log == log, "the decision path does not replace the ring");
  CHECK(log->count == 4 && log->total == 7, "the oldest records are overwritten: count %ld total %llu", log->count, log->total);
  expect_record(log, 0, 4, 10 * MS, 2, 4, HEY_SCALE_MAX_CLAMP, 1, 0, 0);
  expect_record(log, 1, 5, 10 * MS, 3, 4, HEY_SCALE_COOLDOWN_HOLD, 0, 0, 0);
  expect_record(log, 2, 6, 210 * MS, 3, 1, HEY_SCALE_SHRINK, 0, 1, 0);
  expect_record(log, 3, 7, 210 * MS, 2, 1, HEY_SCALE_IDLE_HOLD, 0, 0, 0);

  /* A pool of fixed size never consults the policy, so its ring stays empty. */
  HeyStatelessWorkerPool fixed;
  memset(&fixed, 0, sizeof(fixed));
  pthread_mutex_init(&fixed.mutex, NULL);
  fixed.worker_count = 2;
  hey_stateless_worker_decision_log_enable(&fixed, 2);
  hey_stateless_worker_update_desired_locked(&fixed, 5 * MS);
  CHECK(fixed.decision_log && fixed.decision_log->count == 0 && fixed.desired_workers == 2, "a fixed pool logs no decision");
  free(fixed.decision_log);

  pthread_mutex_lock(&hey_stateless_worker_pools_mutex);
  hey_stateless_worker_pools = pool->next;
  pthread_mutex_unlock(&hey_stateless_worker_pools_mutex);
  free(pool->decision_log);
  pool->decision_log = NULL;
  return failures == 0;
}

int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "";
  int ok = 0;
  if (strcmp(mode, "policy") == 0) ok = test_policy();
  else if (strcmp(mode, "climb") == 0) ok = test_climb();
  else if (strcmp(mode, "same") == 0) ok = test_same();
  else if (strcmp(mode, "ring") == 0) ok = test_ring();
  else { fprintf(stderr, "usage: %s policy|climb|same|ring\n", argv[0]); return 2; }
  if (!ok) return 1;
  printf("%s: ok\n", mode);
  return 0;
}
