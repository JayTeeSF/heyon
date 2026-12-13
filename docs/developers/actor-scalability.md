# Actor scalability

JAyoTee actors are lightweight isolated mailbox processes scheduled as one-message turns on a bounded native worker pool. Ordinary compiled actors do not own operating-system threads. Actor state and FIFO mailbox order remain private while workers execute runnable turns in parallel.

## Which actors get the pool, and which still get a thread

The runtime has two actor implementations, and the difference between them is a
ceiling rather than a speed. A **pooled** actor is a step function driven by the
scheduler's fixed worker set; it costs one actor record, and how many you can
have is bounded by memory. A **dedicated-thread** actor is a body blocked on its
own OS thread; it costs a thread stack, and the host stops granting threads near
4,096, at which point `spawn` raises.

Measured on one arm64 Darwin box over `benchmarks/hey/actor_capacity.jyt`, same
source:

| model | capacity | bytes/actor (RSS slope) | allocated per spawn |
| --- | --- | --- | --- |
| pooled, native pipeline (`jayotee`, `jayotee build`) | 100,000 (memory-bound) | 225 | 224 |

The 32 bytes above the 192-byte actor record are the `HeyValue` handle `spawn` returns to the caller. Two independent instruments agree on the decomposition: an RSS slope, and `test/regression_1195_actor_footprint_bound.sh`, which asserts allocated bytes per spawn from the runtime's `xmalloc_bytes` counter at `192 + 32 = 224`.

**Every `spawn` and `supervise` in a compiled program or interactive `jayotee` session is pooled.** A supervisor is an actor the worker pool runs one message at a time, and its child is pooled on the same worker set, so supervision trees have no OS thread ceiling. `stop sup` returns only after the child has exited without blocking a worker thread inside the supervisor (`test/gate_actor_pool_default.sh`).

## Resident actor capacity

`benchmarks/hey/actor_capacity.jyt` creates dormant actors and reports creation time, resident-memory growth, sample-based capacity, and observed RSS per actor. Its memory percentage is capped at 80%. Linux runs respect effective cgroup limits as well as available memory, so the benchmark stops before exhausting the host or container.

Use this benchmark for resident actor density. A billion actors is not a fixed language guarantee: capacity depends on actor state, mailbox contents, allocator behavior, and physical memory.

## Parallel fan-out

`benchmarks/hey/actor_fanout.jyt` keeps many actors runnable and reports elapsed time and memory growth. Use it for scheduler throughput. A process ring usually has one runnable actor and primarily measures handoff latency, not all-core parallelism.

Compile it normally:

```sh
./bin/jayotee build benchmarks/hey/actor_fanout.jyt -o build/actor-fanout
```

Then compare the same workload across worker counts:

```sh
for workers in 1 2 4 8 16
do
  HEY_WORKERS="$workers" ./build/actor-fanout 20000 200
done
```

## Scheduler diagnostics

Detailed counters are deliberately opt-in because measurement must not add permanent hot-path synchronization:

```sh
HEY_WORKERS=4 HEY_SCHEDULER_STATS=1 \
  ./build/actor-fanout 20000 200
```

At shutdown the runtime writes one `HEY_SCHEDULER_STATS` JSON object to stderr with worker count, ready-depth high-water mark, enqueue/dequeue counts, processed turns, steals, sleep events, and wake signals. Compare counters only across identical actor workloads. Use profiling-disabled runs for promoted performance numbers.

## Current evidence

Million-actor residence and fast bulk shutdown are proven in the maintained Linux diagnostic. Per-worker ready queues and stealing are also correct. However, tiny actor turns still become slower as workers increase. This means the next bottlenecks are outside the former global ready queue: actor registry operations, mailbox mutexes, message allocation/recycling, reference counting, and generic boxed-value operations.

A naive bounded-spin experiment increased steal traffic and was removed. Future worker spinning or parking changes must improve repeated results across several worker counts rather than merely reducing one internal counter.
