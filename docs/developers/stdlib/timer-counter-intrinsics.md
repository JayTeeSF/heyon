# Timer and counter semantic intrinsics

Status: roadmap/design note. This is not implemented yet.

JAyoTee should avoid introducing numeric subtypes just to make common runtime values safer or faster. `Timer` and counter-style modules can be standard-library porcelain with compiler-recognized intrinsic contracts underneath.

The pattern is:

```text
Public API: nice module abstraction
Compiler view: known primitive with invariants
Backend view: target-specific lowering
```

This keeps the language small while still giving the compiler enough facts to optimize and validate code.

## Timer

A `Timer` module should expose monotonic time and elapsed-duration helpers:

```jayotee
let timer = Timer.start()
# work
let elapsed = timer.elapsed_ns()
```

Suggested public surface:

```text
Timer.now_ns      -> monotonic instant
Timer.start       -> captured monotonic start instant
Timer.elapsed_ns  -> non-negative duration in nanoseconds
Timer.elapsed_s   -> floating reporting value derived from elapsed_ns
```

Compiler contract:

```text
Timer.now_ns is effectful and nondeterministic.
Timer.now_ns must not be reordered across observable effects unless a future explicit rule allows it.
Timer.elapsed_ns returns a monotonic nanosecond count whose elapsed differences cannot be negative.
Timer.elapsed_s is derived from elapsed_ns and exists for reporting, not as the core duration value.
```

The important value category is not unsigned arithmetic. It is a signed integer duration with a non-negative proof:

```text
elapsed duration = nanosecond count that is non-negative when produced by Timer difference APIs
```

That gives the optimizer a useful fact without inheriting unsigned wraparound bugs. For example, a branch checking whether a trusted elapsed duration is negative can be eliminated.

The product compiler lowers this contract through HIR and MIR to one portable runtime intrinsic. The runtime selects the platform monotonic clock; the REPL calls the same service. Source behavior must not depend on the host primitive.

## Counter families

A single vague `Counter` would hide too much. Split the semantics so the compiler/runtime can use stronger facts:

```text
Counter              mutable non-negative count
MonotonicCounter     count that only increments
AtomicCounter        shared/thread-safe counter
ReductionCounter     worker-local counts merged at a structured join
```

Shared facts:

```text
Counter.value >= 0
Counter.increment mutates state
Counter.increment_by(k) is a checked add when k >= 0
Public APIs cannot underflow
Overflow behavior must be explicit: trap, saturate, or return an error
```

Specialized facts:

```text
MonotonicCounter never decreases.
AtomicCounter.increment must preserve explicit atomic ordering.
ReductionCounter is valid only across structured job/supervisor joins.
ReductionCounter may be privatized per worker and merged at the join point.
```

The biggest optimization is not choosing unsigned integers. It is recognizing reduction semantics. A hot parallel loop should not need every worker to perform expensive atomic increments when the work can be represented as worker-local counts plus a final sum.

Possible JAyoTee shape:

```jayotee
let c = Counter.new()
c.increment()
c.increment_by(5)
let n = c.value()
```

Current worker-backed reduction shape:

```jayotee
worker CountValid(item)
  if item.valid?()
    return 1
  end
  return 0
end

program
  let Counts = Jobs.define('Counts', CountValid, count: 8, capacity: 1024)
  let receipts = []

  for item in items
    set receipts = [...receipts, Counts.enqueue(item)]
  end

  let total = 0
  for receipt in receipts
    let result = Jobs.result(Counts, receipt, 5000)
    if result.ok
      set total = total + result.value
    end
  end

  says total
  Counts.stop()
end
```

A future specialized reduction may lower to worker-local counts plus one structured merge:

```text
worker_1_count += 1
worker_2_count += 1
...
global_count = sum(worker_counts) at the structured join
```

## Compiler-owned invariants

The compiler may record private facts such as:

```text
this value cannot be negative
this value only increases
this operation reads time and is not pure
this counter can be reduced across workers
```

These facts enable efficient lowering and safety checks without adding source syntax or requiring application authors to maintain compiler metadata.

## Language and backend contracts

Document behavior rather than storage declarations:

```text
Timer.now_ns:
  - returns a monotonic timestamp
  - effectful and nondeterministic
  - lowered as a backend/runtime intrinsic

Timer elapsed/difference operations:
  - return non-negative nanosecond counts
  - support reporting conversions

Counter:
  - never exposes a negative value
  - underflow is unavailable through the public API
  - overflow behavior is explicit

MonotonicCounter:
  - never decreases
  - useful for metrics, ids, and sequence numbers

AtomicCounter:
  - has explicit atomic semantics
  - lowers to host atomics or runtime helpers

ReductionCounter:
  - is valid only across structured Job/supervisor joins
  - may be privatized per worker and merged at the join
```

## Roadmap rule

Start as standard-library modules backed by runtime intrinsics. Add tiny source-level specs first, then carry the shared contracts through HIR, MIR, direct LLVM, and the REPL. Keep storage and optimization decisions compiler-owned.
