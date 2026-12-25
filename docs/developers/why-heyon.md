# Why Heyon?

**Many threads. One language.** *An expressive native language, woven from proven ideas and built for parallel work — woven for clarity, built for speed.*

Heyon aims to make concurrent native applications read like ordinary application code:

```text
immutable values
  -> functions
  -> lexical modules and explicit public surfaces
  -> isolated actors
  -> stateless workers and managed Jobs
  -> native executable
```

## Values stay understandable

```heyon
program
  let user = {name: 'Ada', visits: 1}
  let next = {...user, visits: user.visits + 1}
  says "#{next.name}: #{next.visits}"
end
```

The original `user` never changes. Arrays and records are safe to pass between functions, actors, workers, and Jobs because ordinary code does not mutate shared values.

## Behavior is explicit

Modules expose named functions and the forms callers may use:

```heyon
module Accounts
  fn deposit(account, amount)
    return {...account, balance: account.balance + amount}
  end

  exposes deposit forms: [:qualified, :unqualified, :dotted]
end
```

Imports choose qualified, unqualified, receiver, and operator forms lexically. Receiver-looking code remains an ordinary statically selected function call.

## Concurrency has distinct responsibilities

- **Actors** own identity and persistent private state.
- **Workers** perform replicated stateless work over bounded queues.
- **Jobs** add receipts, results, retries, cancellation, durability, and metrics.
- **Streams** build bounded transformation chains over workers and Jobs.

Heyon does not make callers manually coordinate shared mutable objects or expose one vague concurrency primitive for every problem.

## Specs live beside programs

```heyon
spec 'answer'
  expect stdout "42\n"
end

program
  says 40 + 2
end
```

```sh
./bin/heyon test answer.hey
```

## One compiler owns source meaning

```text
source -> tokens -> Core AST -> resolved names -> Typed HIR -> MIR-SSA -> LLVM SSA + ThinLTO OS PAL
```

Token boundaries, precedence, import selection, receiver calls, operator binding, range proofs, ownership, and diagnostics each have one authoritative stage across scripts, binaries, tests, and interactive `heyon`.

## Native output remains inspectable

Reflection sidecars preserve function/module source identity without embedding a second unrestricted compiler in every application. Restricted evaluation remains an explicit REPL capability.

## Continue

- [Quick start](00-quick-start.md)
- [Language guide](01-language-guide.md)
- [Modules and imports](modules-and-packages.md)
- [Concurrency and Jobs](concurrency-and-jobs.md)
