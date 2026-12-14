# Actors and mailboxes

Actors own identity and private mutable state. Each actor processes one mailbox message at a time, so application code does not coordinate shared mutable objects or locks.

## Define state and handle messages

```jayotee
actor Counter(reply_to)
  state count = 0

  receive message
    set count += message.amount
    send reply_to, count
  end
end
```

Actor parameters are immutable inputs. `state` persists between mailbox turns. `set` may update only state owned by the active actor, monitor, or supervisor.

## Spawn, send, join, and stop

```jayotee
actor Printer
  receive value
    says value
  end
end

program
  let printer = spawn Printer
  send printer, 'hello'
  join printer
end
```

Messages own the values transported through the mailbox. No raw pointer, borrowed compiler value, or shared mutable application object crosses the boundary.

## Multiple messages

```jayotee
actor Accumulator(reply_to)
  state total = 0

  while true
    receive message
    if message.kind == 'add'
      set total += message.value
    else
      if message.kind == 'read'
        send reply_to, total
      else
        if message.kind == 'stop'
          exit
        end
      end
    end
  end
end
```

Mailbox order is FIFO for messages delivered to one actor. Cross-actor completion order is intentionally not a global ordering guarantee.

## Immutable helpers

Keep pure calculations in ordinary functions and use actor state only for identity-bearing coordination:

```jayotee
fn next_balance(balance, amount)
  return balance + amount
end

actor Account(reply_to)
  state balance = 0

  receive amount
    set balance = next_balance(balance, amount)
    send reply_to, balance
  end
end
```

The same helper can be called by ordinary code, actors, workers, and Jobs.

## Zero-copy sends and last-use moves

Sending a large immutable array or record to another actor doesn't deep-copy it.

- **Freeze-on-share with atomic reference counting:** When you send an immutable container that you still need in the sender, JAyoTee freezes it onto an atomic reference count and passes the handle straight through the mailbox with zero copying. Both actors read the same memory safely, and neither can mutate the other's view.
- **Last-use unique moves:** When the compiler proves you're the sole owner of a value and won't read it again after `send`, it hands the whole value straight into the mailbox without even bumping a reference count.
- **Bounded inline idle turns:** When a target actor is idle and ready to run, the runtime can execute a bounded inline turn without unnecessary context switches, and reclaims idle fiber stacks automatically.

No raw pointer, borrowed compiler value, or shared mutable application object ever crosses a mailbox boundary.

## Supervision, budgets, and failure

JAyoTee fails fast, the Erlang way: a runtime error (or `fail`) inside an actor ends **that actor only**. Other actors and the program keep running. Nothing catches the error; the actor's relationships decide what happens next.

- The failed actor's exit reason is `error: <message>`. Its mailbox is released.
- Messages it sent before the failure are delivered.
- A **monitor** on it reports `event: exit` and that reason.
- A **linked** actor ends with reason `linked_exit`.
- A **supervisor** is told at once and restarts the child from its start arguments. More than `max` restarts within 5 seconds ends the supervisor itself with `error: supervisor restart limit reached`, so its own monitors, links, and supervisor see the failure move up a level.

```jayotee
actor Parser
  receive text
    says Int(text)             # 'ab' ends this actor, nothing else
  end
end

program
  let sup = supervise Parser max 3
  send sup, 'ab'               # the child fails; the supervisor restarts it
  sleep 50
  send sup, '42'               # the restarted child prints 42
end
```

As in Erlang, mail already queued at a child when it fails is released with it, not handed to the restarted child.

### Execution budgets and graceful-then-interrupt stop

Runaway loops shouldn't wedge a server forever. JAyoTee enforces bounded execution and graceful shutdown across actors, Jobs, and Web handlers:

- **Web requests:** Each `Web.serve` request has a 30-second execution budget by default (`JYT_WEB_REQUEST_BUDGET_DEFAULT_MS = 30000`). A handler that exceeds its budget unwinds cleanly at the next safepoint without taking down the server.
- **Actor turns:** Set `JYT_ACTOR_TURN_TIMEOUT_MS` to cap any single actor turn; a turn that runs past its budget stops that actor with `error: actor turn budget exceeded` so its supervisor can restart it.
- **Graceful-then-interrupt `stop`:** Calling `stop` on an actor gives the active turn a grace period to finish cleanly (5 seconds by default, configurable with `JYT_ACTOR_STOP_GRACE_MS`). If a pure-JAyoTee loop is still running when the grace window expires, the runtime interrupts it at the next safepoint.
- **Jobs:** A Job attempt that hits a runtime error fails with error kind `runtime_error` (applying `retries` and dead letters as usual). A Job defined with `attempt_timeout_ns:` fails an overdue attempt with error `timeout`, and `Jobs.cancel` gives active attempts a 5-second grace window (`JYT_JOBS_CANCEL_GRACE_MS`) before interrupting them at a safepoint.
- **Mailbox ceilings:** An actor whose mailbox passes its ceiling ends with reason `budget: mailbox_ceiling` and its queued mail is released; senders never see an error. The default ceiling is 1,048,576 queued messages; `spawn Worker(args, mailbox_ceiling: 1000)` sets a lower one.

Watch out: blocking native C calls cannot be interrupted mid-call — the compiler's `L-ACT-37` check flags blocking native extensions invoked straight from actor turns or Web handlers so you run them on a bounded worker or Job instead. A runtime error in the main program, outside any actor, request, or Job, still ends the process with status 70.

## When to use an actor

Use an actor when the concept needs persistent identity or serialized mutable state. Use a function for pure transformation, a worker for replicated stateless work, and Jobs when callers need receipts, retries, cancellation, durability, or metrics.
