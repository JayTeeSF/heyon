# Regions and reuse: how Jayotee avoids per-value allocation, and why it is correct

Status: shipped and active in `v0.99.617a` across `stdlib/HeyMirFacts.hey`, `HeyMirLiveness.hey`, `HeyMirOwnership.hey`, `HeyMirVerify.hey`, and the `REGIONS` slab arena in the C OS `PAL` (`hey_region_push` / `hey_region_pop`). Run `jayotee explain --ownership --regions FILE.jyt` on any program to inspect which bindings stay in a region, get scalar-replaced, or reuse memory in place. Following the Maintainer's D3 ruling (2026-10-21), escape, borrow, Perceus reuse, and region facts are computed over structured `HeyIr.hey` SSA-MIR graphs from numeric `(unit_id, node_id)` call identities — never from operation spellings or raw MIR text — and independently verified by `HeyMirVerify.hey` before LLVM emission. The original design notes below explain why each invariant holds.

## The problem

Jayotee values are immutable. A program that builds a record, reads it and drops it pays for one allocation per
record, one reference-count update per share, and one free per record, walked one value at a time. Programs
that build trees (a parsed document, a JSON response, a syntax tree, a binary tree) or rebuild a record per
loop iteration spend most of their time in `malloc`, `free` and the release walk, not in their own logic.

Two well-studied techniques remove that cost without changing what a program means:

- **Regions** (Tofte and Talpin, *Region-Based Memory Management*, 1997; the MLKit; Cyclone; Go's escape
  analysis; HotSpot's scalar replacement). Values whose whole lifetime fits inside one scope are allocated
  together from one block and freed together when the scope ends.
- **Reuse** (Reinking, Xie, de Moura and Leijen, *Perceus: Garbage Free Reference Counting with Reuse*, 2021;
  Lean 4's reset/reuse). When a value is uniquely owned and dead after an operation, the operation writes its
  result into the dead value's memory instead of allocating.

Jayotee uses both. Which one applies at a site is decided from the same facts (below); neither is ever chosen by
recognising a program, a function name or a benchmark.

## Rule zero: no special cases

An auditor should be able to check these properties directly in the code:

1. No fact mentions a function name, a field name, a file name or a benchmark. Facts are computed from MIR
   structure: binding identities, resolved call targets (`@t` identities), decoded aggregates and declared
   runtime result plans.
2. Every fact is a fixpoint over the whole module, computed the same way for every function.
3. A fact that cannot be proved is not claimed. A missing fact costs an allocation, never correctness.
4. The lowering never trusts a fact it did not see verified: the MIR verifier recomputes every fact from the
   decoded MIR and refuses a module whose recorded facts disagree (`ownership verify:` errors).
5. Regions cannot cause a use-after-free, by construction (see "Why a region is always safe" below): a
   region's memory is returned only after every object in it has been released by ordinary reference
   counting. A wrong fact can only keep memory alive longer; the tests count regions that outlive their
   scope and require zero, so a wrong fact is found as a test failure, never as memory corruption.

## The facts

All facts live in MIR. HIR supplies resolved identities; LLVM only obeys plans.

### F1. Fresh result (per function)

A function *returns a fresh graph* when every value it can return is newly built by that call and shares
nothing with any value that existed before the call. A value is fresh when it is:

- a literal (record, map, array, string, number, boolean, nil) whose parts are all fresh or scalars;
- the owned result of a runtime operation whose declared result plan is `owned` and which copies its inputs
  (for example string concatenation, `Text.split`, number formatting); the plan is declared once per runtime
  operation in the runtime result table, not inferred per program;
- the result of a call to a function that returns a fresh graph (this makes the fact recursive; it is a
  greatest fixpoint, so recursive builders such as tree constructors are claimed);
- a local binding whose initializer is fresh and which is used only to build the returned value.

A function that returns a parameter, a captured value, a global, or anything read out of a non-fresh value is
not fresh. A function with any effect that could publish one of its allocations elsewhere (an actor send, a
store into a module value, a callback) is not fresh.

### F2. Escape (per binding and per parameter)

A use *escapes* its scope when the value can be reached after the scope ends: returned, stored into a value
that outlives the scope, sent to an actor or a Job, captured by a callable, or passed to a parameter that
itself escapes. Reading a field, comparing, iterating, measuring, formatting into a fresh string, and passing to
a *borrow-only* parameter do not escape.

A parameter is *borrow-only* when no use of it, or of anything read out of it, escapes (a greatest fixpoint
over the call graph, like F1).

### F3. Region scope (per site)

A fresh graph gets a region when all of its uses are non-escaping uses inside one scope. The region is tied to
the smallest such scope: one statement (a temporary passed to a borrow-only call), one loop iteration, or one
call. Regions are never tied to a loop as a whole, so a loop never accumulates garbage across iterations (the
MLKit's known failure mode).

### F4. Unique and dead (per operation), for reuse

A value is *unique* when exactly one owner holds it, and *dead after* an operation when no later use reads it.
`set stats = put(stats, key, value)` on a unique, dead-after `stats` updates in place; rebuilding a record from
a unique, dead-after record of the same shape writes into the old record's memory.

### One solver

F2 and F4 are dataflow facts over the same control flow, solved by one worklist solver over bit sets (forward
for "definitely consumed", backward for liveness and last use), as in any compiler textbook (see also
static analysis research on uninitialized locals). Jayotee's immutability
keeps every transfer function simple: only local bindings change, there is no aliasing through mutation, and
a `let` that is never `set` is assigned exactly once.

## Lowering

- **Region scope entry**: `hey_region_push` makes a new region the thread's active region.
- **Allocation**: while a region is active, record and array headers with their entry storage, and inline
  string backings, are carved from the region's blocks (a pointer bump) and carry a region flag in their
  header. Everything else (keys, hash indexes, adopted string buffers, I/O handles) is allocated as usual.
- **Reference counting is unchanged.** Clone increments, release decrements and walks children exactly as
  before, so copy-on-write's uniqueness test stays valid. The only difference is the last step: when a
  region object's count reaches zero, it tells its region (one atomic decrement of the region's live-object
  count) instead of calling `free`.
- **Region scope exit**: `hey_region_pop` marks the region closed. If its live-object count is zero, its
  blocks go back to a per-thread pool at once; otherwise the region stays alive and is returned when its last
  object dies.
- **Failure**: a runtime error that unwinds through a region scope pops the region (the recovery record holds
  the active region), so failed actor turns and requests close their regions too.

## Why a region is always safe

A block of region memory is reused only when (a) the region is closed and (b) its live-object count is zero.
The count is incremented for every object carved from the region and decremented exactly where the ordinary
runtime would have called `free` on that object, which reference counting already guarantees happens only after
the last reference is gone. So no reference into region memory can exist when the memory is reused. This holds
whatever MIR concluded; MIR's facts only decide where regions are opened, which affects how soon memory comes
back and how much allocation work is saved. A checked mode (`HEY_REGION_CHECK=1`) also verifies that no
region object is ever passed to `free` or `realloc` and reports every region that outlives its scope.

## Choosing between a region and reuse

- Build, read, discard (trees, parsed documents, responses): region.
- Update a value in a loop (accumulators, maps of records): reuse.
- Both facts true: reuse, because it needs no new memory at all.
- Neither: ordinary reference counting, exactly as before.

## How it is tested

- **Differential corpus** (`test/fixtures/regions/`): programs of different shapes that must take a region
  (lists, maps of records, a recursive-descent parser, a JSON round trip, a tree) and an escaping twin of each
  that must not. The gate checks the MIR plans, the outputs (identical with the optimisation disabled), zero
  regions that outlive their scope, and zero leaks under `leaks --atExit`.
- **Mutation checks**: removing a verifier rule, or forcing a fact true where it is false, must make the gate
  fail (a region outlives its scope, a leak appears, or the output differs).
- **Benchmarks** are measured after the corpus passes, never used to shape a rule.

## History

0.99.603a had a narrow version (`; regionsite`) whose producer rule admitted only records of integers built by
recursive calls, which in practice matched one benchmark. It was deleted in f8833eff0 (2026-10-21). Its fact
definitions F1 to F3 were sound and are restored here, computed on structured MIR, and widened to records, arrays and strings, with
safety made independent of the analysis by the live-object count.
