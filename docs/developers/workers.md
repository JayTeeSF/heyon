# Stateless workers

Workers are Jayotee's low-level parallel-work primitive. A worker handles one immutable message, retains no persistent state, and runs as a lightweight turn on the runtime-managed bounded OS-thread scheduler.

Use an actor for identity and persistent state. Use a Job when the runtime should own receipts, results, retries, cancellation, idempotency, durability, metrics, and lifecycle.

For the higher-level lifecycle and reliability model, read [Concurrency and Jobs](concurrency-and-jobs.md).

## Built-in surface

No import is required for:

```jayotee
worker ParseLine(line)
  return parse_line(line)
end

let parsers = workers(ParseLine, count: 8, capacity: 1024)
let accepted = parsers.enqueue('Ada,42')
let status = parsers.status()
parsers.stop()
```

`import 'stdlib:Workers'` adds qualified helpers such as `Workers.await_idle(pool, timeout_ms)`.

## Declaration rules

A worker:

- accepts exactly one immutable message;
- may create immutable locals with `let`;
- may call functions, perform I/O, return a value, or send messages;
- cannot declare actor `state`;
- cannot use actor `receive` or `become`;
- cannot retain mutable state between messages.

## Pool construction

```jayotee
let parsers = workers(ParseLine, count: 8, capacity: 1024)
```

- `ParseLine` is the worker value, passed without calling it.
- `count` is the number of stateless worker instances available to this pool.
- `capacity` is the maximum number of messages waiting to start.

The instances share the runtime's managed thread pool. `count: 8` does not create eight dedicated operating-system threads.

## Enqueue and backpressure

```jayotee
if parsers.enqueue(line) == false
  warn 'parse queue is full'
end
```

`enqueue` returns `true` only when the bounded queue accepted the message. A closed or full pool returns `false`; it never grows an unbounded hidden queue.

Bare pools discard ordinary return values. Send a reply message when the caller owns routing, or use a Job when the runtime should retain results.

## Status fields

```jayotee
let status = parsers.status()
```

- `workers`: configured worker instances;
- `capacity`: waiting-message limit;
- `queued`: messages waiting to start;
- `active`: handlers currently executing;
- `idle`: instances available for work;
- `enqueued`: accepted messages since creation;
- `started`: messages whose handler began;
- `completed`: finished handler turns;
- `rejected`: messages rejected by backpressure or closure;
- `queue_wait_avg_ns`: average enqueue-to-start latency;
- `queue_wait_max_ns`: largest observed enqueue-to-start latency;
- `closed`: whether the pool rejects new work.

## Shutdown

```jayotee
parsers.stop()
```

Stopping rejects new messages, releases queued messages that never started, allows active turns to finish, and closes the lightweight worker instances.

See [Concurrency and Jobs](concurrency-and-jobs.md) for managed reliability and result handling.

## Shared function optimization

Pure helper functions called by ordinary code, actors, and workers compile once through the same HIR/MIR/LLVM function path. Actors and workers retain distinct mailbox, scheduling, state, and lifecycle envelopes.
