# Language influences

## Ruby

Keep the joy: low ceremony, great strings, good names, and expressive code.

## Native systems languages

Produce compact native executables through semantic HIR, ABI MIR, and LLVM. Keep manual memory, platform ABI, and toolchain details behind ordinary Jayotee values and runtime services.

## JavaScript object practice

Jayotee object notation borrows the practical literal shape common in JavaScript style guides: use literal objects, prefer readable properties, and quote only keys that are not identifiers. Jayotee does **not** copy JavaScript's prototype model.

```jayotee
let user = {name:'Ada', visits:2, 'data-id':123}
```

## Erlang/OTP

Isolated actors, mailboxes, fail-fast thinking, links, monitors, and supervisors are core influences. Actors remain the right abstraction for identity and persistent private state.

## Pony

Data-race avoidance matters. Jayotee avoids shared mutable state across actors and workers by default.

## Go

Jayotee borrows operational practicality: native binaries, useful tooling, runtime diagnostics, bounded OS-thread pools, worker-local scheduling, and managed parallel execution. Jayotee does not copy channels into the public language; stateless workers, Jobs, and streams provide the ordinary parallel-work surface.

## Lisp

AST clarity and code transformation matter, but macros wait until the language core and compiler contracts are stable.

## Concurrency direction

Jayotee presents one model:

```text
immutable values
  + isolated stateful actors
  + replicated stateless workers
  + runtime-managed Jobs
  + worker-backed functional streams
```

Actors use `spawn`, messages, mailboxes, `receive`, `join`, `stop`, links, monitors, and supervisors when work requires identity or persistent state. Workers drain bounded shared work mailboxes when work is stateless. Jobs own operational policy. Streams provide familiar pipelines without exposing general-purpose channels.

Source `await` suspends an actor around native readiness; it does not create a separate task model. Internally, the runtime may use worker threads, queues, work stealing, readiness reactors, and continuations while preserving actor isolation, worker statelessness, mailbox order, and backpressure.
