# Jobs, workers, queues, and streams

## Decision

Jayotee's public concurrency model is:

```text
immutable values
stateful isolated actors
stateless replicated workers
runtime-managed Jobs
worker-backed streams
```

General-purpose channels are not part of the user-facing language. Runtime queues remain private implementation machinery.

## Workers

A worker declaration describes one stateless handler:

```jayotee
worker ParseLine(line)
  return parse_line(line)
end
```

Workers accept exactly one immutable message and retain no mutable state between messages. A fixed-size pool drains one bounded shared work mailbox:

```jayotee
let parsers = workers(ParseLine, count: 8, capacity: 1024)
parsers.enqueue(line)
```

This low-level API is appropriate for simple in-process parallel work.

## Jobs

Jobs are approved language declarations because they name a durable operational contract, not merely a convenience wrapper around a function call:

```jayotee
job ParseLines
  worker ParseLine

  workers {
    min: 2,
    max: 16
  }

  scale {
    target_queue_latency: 100.milliseconds
  }
end
```

Callers use the named Job rather than constructing mailboxes or instances:

```jayotee
ParseLines.enqueue(line)
```

Jobs own bounded mailboxes, worker lifecycle, acknowledgements, retries, timeouts, cancellation, backpressure, dead letters, metrics, supervision, and scaling policy. Defaults should make ordinary declarations short. Advanced users may replace policy objects without replacing the concurrency model.

## Delivery semantics

The reliability milestone uses at-least-once delivery. Jobs must document that handlers can be retried and should be idempotent where practical. Acknowledgement occurs only after successful handler completion. Exhausted work moves to a dead-letter mailbox with original payload, attempt count, and failure information.

## Scaling

Queue wait latency is the primary scaling signal. Queue depth, worker saturation, memory, CPU, and error rate are secondary constraints. Scaling is bounded by explicit minimum/maximum workers and rate-limited creation/shutdown.

## Streams

Parallel stream operations are Jobs pipelines with familiar syntax:

```jayotee
Files.lines(path)
  .map(parse_line, workers: 8)
  .filter(valid?, workers: 4)
  .each(process, workers: 8)
```

Stages communicate through bounded internal queues and apply backpressure automatically. `.through(Job)` connects a stream to a named Job.

## Ordering

Use sequence tagging and `.resequence` when only result order matters. Use `partition_by` when messages sharing a key must execute serially. Different partitions remain parallel.

## Runtime boundary

The runtime may use queue nodes, work stealing, condition variables, atomics, or platform completion APIs internally. None of those mechanisms may expose shared mutable state or channel ownership to Jayotee programs.
