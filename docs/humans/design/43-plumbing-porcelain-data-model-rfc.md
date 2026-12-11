# Concurrency plumbing and porcelain boundary

## Stable language/runtime plumbing

Jayotee keeps a small set of concurrency capabilities:

- immutable values and ownership-safe transport;
- isolated actors with serial private-state turns;
- stateless worker declarations;
- bounded runtime-private mailboxes;
- managed OS-thread scheduling;
- supervision, links, monitors, cancellation, and readiness;
- sequence tags and partition keys as generic runtime metadata.

There is no public general-purpose channel primitive.

## Public porcelain

Jobs are the normal background-work interface. They compose worker declarations with policy for queue capacity, receipts, retries, timeouts, dead letters, scaling, metrics, and supervision.

Streams are functional porcelain over Jobs and workers. `map`, `filter`, `each`, `.through(Job)`, and `.resequence` should look like normal collection pipelines while the runtime owns bounded stage queues and backpressure.

## Why actors and workers are separate

Actors have identity and persistent private state; serial mailbox processing is part of their semantics. Workers are interchangeable and stateless; multiple instances may drain one mailbox in parallel. Making this distinction explicit lets the runtime optimize parallel work without weakening actor isolation.

## Policy replacement

Jobs should provide safe defaults and allow advanced replacement of retry, scaling, scheduling, mailbox, and dead-letter policies. Replacing policy must not expose raw shared queues or mutable channel endpoints.

## Data boundary

In-process messages may carry ordinary immutable Jayotee values, callables, actor handles, and opaque I/O handles where ownership permits. Durable/distributed Jobs will require an explicit serializable payload contract; that future boundary must not retroactively force all local messages into JSON.
