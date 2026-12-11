# Function optimization inside actors and workers

Actors and workers do not need a second expression optimizer. Their bodies already use the same parser, semantic expression analysis, HIR calls, ABI MIR calls, and direct-LLVM function bodies as ordinary functions.

```jayotee
fn transform(value)
  return value * 3 + 1
end

worker TransformWorker(message)
  send message.sink, transform(message.value)
end

actor TransformActor(sink)
  receive value
  send sink, transform(value)
  exit
end
```

The compiler emits one `transform` function body. Direct calls, worker handlers, and actor mailbox steps call that same optimized body.

The envelopes remain intentionally different:

- a function is a synchronous call;
- a worker adds bounded queue admission, scheduling, and replicated stateless handlers;
- an actor adds identity, a mailbox, isolated persistent state, ordering, and lifecycle.

Turning actors into syntactic aliases for functions would not remove those costs. It would instead obscure the semantics that make actors safe. The productive optimization boundary is to keep pure work in ordinary functions, optimize those once, and make actor/worker runtime envelopes as small and measurable as possible.

Performance comparisons must separate helper execution from queue wait, mailbox delivery, scheduling, state ownership, and shutdown. A faster helper benefits all three forms; it does not make asynchronous delivery free.
