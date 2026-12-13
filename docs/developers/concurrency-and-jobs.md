# Concurrency and Jobs

JAyoTee separates four concerns:

- functions transform immutable values;
- actors own persistent private state;
- workers perform stateless replicated work;
- Jobs add lifecycle and operational policy around work.

General-purpose public channels are not the application model.

## Stateless workers

```jayotee
worker ParseLine(line)
  return parse_line(line)
end

program
  let parsers = workers(ParseLine, count: 8, capacity: 512)
  let receipt = parsers.enqueue('Ada;21.5')
  says receipt.accepted
  parsers.stop()
end
```

A worker handles one immutable message at a time and retains no state between messages.

## Jobs

A statically named Job may declare its worker and bounded policy:

```jayotee
job ParseLines
  worker ParseLine
  count: 8
  capacity: 512
end
```

Conditional or function-local construction uses the ordinary library form:

```jayotee
import 'stdlib:Jobs'

let ParseLines = Jobs.define(
  'ParseLines',
  ParseLine,
  count: 8,
  capacity: 512,
)
```

Both forms describe the same runtime contract.

## Receipts and results

```jayotee
import 'stdlib:Jobs'

let receipt = ParseLines.enqueue('Ada;21.5')
if receipt.accepted
  let outcome = Jobs.result(ParseLines, receipt, 5000)
  if outcome.ok
    says outcome.value
  else
    says outcome.error
  end
end
```

A caller timeout bounds only the wait. It does not silently terminate an already-running handler.

## Operational policy and cancellation

Jobs let you declare bounded versions of:

- worker count or adaptive minimum/maximum sizing;
- enqueue capacity and backpressure;
- retained results;
- retries and capped exponential backoff (`backoff_ms` and `max_backoff_ms`);
- per-attempt timeouts (`attempt_timeout_ns`) and graceful-then-interrupt cancellation (`HEY_JOBS_CANCEL_GRACE_MS`, 5 seconds by default before interrupting runaway JAyoTee loops at a safepoint);
- dead letters;
- idempotency keys (`idempotency_capacity`);
- durable journals and replay (`journal_path`);
- metrics and lifecycle.

These policies belong to the Job definition rather than ad hoc caller threads. Use `Jobs.ensure` / `Jobs.lookup` when standing up or finding named pools across modules. See [Workers](workers.md), `stdlib:Jobs`, and [Actors and mailboxes](12-actors-and-mailboxes.md).

## Distributed Jobs (`JobsCluster`)

When work needs to span multiple processes or survive a coordinator restart, `stdlib:JobsCluster` adds four reliability building blocks on top of the same Job model:

- **Durable write-ahead log (`wal_path`):** Appends and syncs job state transitions to a JSON Lines log so a restarting coordinator replays unfinished work cleanly.
- **Fail-closed quorum replication (`quorum_log`):** Accepts `{append, replay}` hooks for replicated storage; if quorum append fails, enqueue rejects fail-closed instead of silently pretending the work is safe.
- **Keyed shard ordering (`partition_by`):** Registers a per-job key extractor so items sharing a business key don't overlap across shards while unrelated keys run in parallel.
- **Automatic `SIGTERM` graceful drain:** `Distributed` installs a `SIGTERM` handler by default (`handle_sigterm: true`, `sigterm_drain_ms: 15000`) backed by `Process.install_sigterm_handler()`, stopping new claims and draining active leases before exit.

## Streams

Streams provide explicit bounded transforms over worker/Job execution:

```jayotee
import 'stdlib:Files'
import 'stdlib:Streams' exposing: [map, filter, collect, unordered, resequence] forms: [:dotted]

let records = Files.lines(path)
  .map(parse_line, workers: 8)
  .filter(valid?, workers: 4)
  .collect()
```

Ordered output is the default. `.unordered()` exposes completion order and `.resequence` restores input order within bounded stage windows.

## Keyed execution

`partition_by:` prevents concurrent execution inside one fixed key shard while allowing other shards to run in parallel. It guarantees non-overlap for a shard, not global completion order.

## Choosing a primitive

| Need | Use |
|---|---|
| Pure synchronous transformation | function |
| Persistent identity/private state | actor |
| Replicated stateless work | worker pool |
| Receipts, retries, durability, metrics | Job |
| Multi-node WAL, quorum, and `SIGTERM` drain | `JobsCluster` |
| Bounded transform chain | Stream |
