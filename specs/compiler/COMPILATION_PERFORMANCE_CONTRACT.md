# Compilation performance and architecture acceptance contract

Date: 2026-09-26
Author: Hey Compiler Maintainers
Reviewed implementation baseline: `cb850b1e76645f3ffbbc6bb0f140fe94b0782c3b` (trunk, after signature indexing).

**Status: specification and implementation plan, not executable gate implementation.** The additional gates below are required acceptance criteria for subsequent performance patches. This documentation commit does not install them in CI, change compiler behavior, or certify a new speed/memory result. Each gate remains pending until it has an executable test, a failing-before receipt, a passing-after receipt, and a withdrawal/mutation falsifier. Existing tests remain mandatory.

Research and source provenance: compiler scaling and memory research (2026-09-26).
Standing authority: the Perceus, higher-order ownership, and compiler-quadratics architecture recorded in [`docs/humans/compiler-pipeline.md`](../../docs/humans/compiler-pipeline.md). This contract changes prioritization, not ownership or layering rules; external implementation code is not supplied by this contract.

## 1. What success means

The maintainer's goal is approximately **50% less compilation wall time**, plus **10% less peak memory, preferably 20%**, relative to a matched POST-signature-index baseline. These are acceptance objectives, not forecasts and not numbers to infer from source inspection.

Measure three distinct lanes:

| Lane | Input and work | What it demonstrates |
|---|---|---|
| A: application compilation | A fixed representative application compiled by the installed, source-identified self-hosted product compiler | The developer-facing objective; this lane must not silently use Stage0 |
| B: compiler-source compilation | A fixed compiler/resolver source graph compiled by an identified compiler, with prerequisite policy recorded | Cost of building the compiler; legitimate seed steps must be labelled |
| C: bounded component/scaling fixtures | Resolver, row emission, HIR proof propagation, ownership fixtures | Mechanism and regression protection, not an end-to-end speedup claim |

A full `make test` duration is a correctness-suite duration, not a substitute for either A or B. A killed build is an incomplete run, not a completed timing baseline. If the original large input cannot complete under the existing safe guard, establish a smaller completed reference input and report the full input's completion status separately.

For each designated primary complete workload, the goal is `median(T_after) / median(T_before) <= 0.50`. The memory floor is a matched peak ratio `<= 0.90`, with `<= 0.80` the stretch goal. Report process-tree RSS and physical footprint separately; choose the platform's primary memory metric before testing and do not select whichever metric happens to improve. A material regression in the other metric requires explanation and maintainer review. Component improvements may land before the combined goal is reached, provided they meet their own correctness/no-regression gates and are not advertised as completing the goal.

The current reported 1,024-call fixture result, 0.579736 s to 0.487658 s, is historical evidence for signature indexing only. Its unchanged 0.13 GB RSS and reported footprint increase from 0.01 GB to 0.04 GB are not memory savings.

## 2. Non-negotiable architectural boundaries

### 2.1 Syntax and semantic identity

Surface sugar must be lowered to canonical semantic operations before the ownership/representation analyses that consume those operations. Diagnostic source text and spans may remain attached; they must not become an alternate grammar or semantic authority in MIR or either emitter.

There is one ProgramResolution event for a compile-session source graph. Call, function-value, binding, provider, and source-unit identity come from the established resolver. Analysis indexes are derived views of these identities, not independent resolvers. Names, source paths, native symbols, archive contents, and provider resemblance cannot substitute for identity.

Preserve canonical source-key deduplication before unit-ID assignment, import/provider authority, scope/shadowing, ambiguous-target errors, and deterministic artifact ordering. Keep physical locators separate from semantic source keys. No new optimization may restore a second SDK provider merely because a namespace spelling matches.

### 2.2 HIR, MIR, emitters

HIR owns semantic facts and structured value/call relationships. For example, evidence that every reachable write stores an integer is semantic evidence; choosing a flat-buffer representation or an ownership-taking ABI is not HIR's decision.

MIR owns representation, lifetime, borrow, consume, transfer, and reuse authorization. Existing `own`, `reuse`, `consume`, `move`, and `ownarg` facts remain the authority, subject to their validators. Both LLVM emitters consume the same validated decisions; neither re-infers ownership, types, targets, or sugar from spelling.

Missing evidence for an OPTIONAL optimization withholds that optimization and preserves the safe representation/ownership path. Missing or contradictory REQUIRED semantic identity is an error, not permission to guess a target. Stale or malformed required MIR authorization must not be accepted as valid proof.

Known-callable specialization must be keyed by resolver-owned target identity and occur before the ownership analysis that relies on the exposed direct edge. Do not implement a compiler-only `reduce_fast`, a name-based reducer whitelist, or source-spelling-specific mutation eligibility.

### 2.3 Lifetime and analysis validity

Preserve Hey value semantics, isolated actors, and the existing language surface. A uniquely owned outer record does not prove that its nested array/map is unique. A borrowed context cannot outlive its owner. Copies/refcount increments, deep copied bytes, and allocation counts are different measurements.

Every derived cache/index has an explicit owner and lifetime. Keys identify the source graph and relevant IR revision; function/binding ordinals from one compilation are not portable identities for another. Invalidate dependent summaries when the IR or declarations change. Do not preserve a stale optimized fact merely to save compilation time.

Do not extend live ranges solely to increase reuse counts. Do not introduce a whole-compilation arena or unbounded query cache without measured peak-live-memory evidence and a release/invalidation design.

## 3. Required implementation sequence

### P0: obtain a trustworthy post-index profile

Use the existing phase-profile and bounded process-tree facilities. Add opt-in aggregate counters only where needed: call/function-value key comparisons, sort decoration count, serialization bytes copied, HIR body/statement visits, candidate evaluations, dependency-edge visits, fact retractions, and live/copy/allocation attribution for nested resolver buffers.

Run the smallest faithful fixture first. Verify profiling OFF/ON semantic parity and bounded overhead. Do not start another large product build while instrumentation is unvalidated. Preserve the established conservative guard and timeout; fail closed if the sampler cannot observe the process tree. A sampled 3 GB trip point is not a guarantee against overshoot: retain headroom and record the overshoot.

### P1: eliminate unnecessary artifact work, in separate patches

1. Replace the all-previous-keys scan in call/function-value uniqueness checking with an adjacent-key check over the already sorted rows. The complete tuple key is `(unit, scope_path, start_line, start_column, end_line, end_column)`. Establish that equal complete keys form contiguous groups under the actual row comparator. Do not compare ambiguous partial prefixes. Preserve current diagnostic choice for multiple duplicates, or explicitly obtain approval for a diagnostic change; the current scan retains the last duplicate encountered.
2. Replace identity-key decoration of artifact STRING rows with the existing stable scalar sort where byte-order and error behavior are equivalent. Do not change generic `sort_by` key evaluation semantics. Signature rows retain their current natural deterministic order rather than acquiring a new sort.
3. Investigate join-once/block construction only after measuring emitted code and copied bytes. Source `acc + row` alone does not prove quadratic physical copying. Preserve the exact empty/nonempty newline behavior, family ordering, and atomic publication.

Do not claim P1 fixes a memory peak that occurs before row emission. It removes a real algorithmic cost and avoidable representation work, but its end-to-end contribution must be measured.

### P2: stop rediscovering HIR call relationships

Keep the existing once-per-form caller-local proof cache and batched parameter-shape analysis. Construct call/argument dependencies once from canonical semantic operands plus resolver identities. Do not move the old per-target text parser into another module and call it structured analysis.

First replace candidate-by-whole-program body scans with indexed relevant uses. Then implement the smallest sufficient monotone worklist for the existing carried-parameter rule, rather than a new general-purpose compiler framework.

For the frozen conjunctive eligibility rule, a parameter is eligible only when its shape is proven, a relevant call exists, every incoming argument has the required local or carried proof, and no unresolved/escaping/open-world use invalidates the assumption. Start optimistically as the existing greatest-fixed-point analysis does; seed known invalid parameters and propagate retractions along reverse dependency edges. A parameter retracts at most once. After graph construction, propagation can be bounded by candidate plus dependency-edge count. Local shape analysis and graph construction are separate costs and must be counted.

The implementer must establish that the actual semantic transfer rule has this form. If it does not, retain a suitable finite monotone solver and publish the revised complexity bound; do not force a different analysis into the boolean model. SCC machinery is not a prerequisite for a boolean retraction worklist. Recursive cycles, outside entries, no-caller cases, and function values must retain their existing conservative meaning.

Exhausting an analysis budget cannot publish an optimistic partial fixed point. Use a sound conservative result or a clear failure according to the pass contract.

### P3: reduce the live working set where the peak actually occurs

Attribute live data during discovery/name traversal/HIR/serialization separately. Distinguish outer accumulator records, nested append-only buffers, syntax trees, source snapshots, row projections, interned values, and analysis indexes. Remove redundant derived storage or end lifetimes at the last real consumer, without discarding diagnostics or semantic facts.

The resolver currently consumes trees again for wrapper facts after name traversal. Therefore deleting all trees immediately after traversal is not an approved shortcut. First identify the minimal neutral facts later consumers need, establish their owner, and prove all remaining consumers are served.

Where uniquely consumed nested buffers are copied because ownership proof is lost, repair the general MIR contract and its transport. Do not widen every object's inline storage, replace immutable source with magic `push` spelling, or optimize only the five-field wrapper while ignoring its expensive child buffer.

Interface caching is a later option only if fresh profiles show repeated dependency work. Cache source-derived semantic/ownership summaries with validated provenance, not archive membership as authority. Keep cold and warm results separate.

## 4. Executable gate backlog

All new gate IDs below are **PENDING IMPLEMENTATION** at this documentation commit. Names identify obligations, not existing scripts. Wire each into the appropriate existing gate/spec runner before marking it enforced. A source grep or this file's presence is not behavioral enforcement.

| ID | Required positive/negative evidence | Required falsifier |
|---|---|---|
| CP-01: provenance/profile | Compiler executable and bundle identities; exact source graph; lane/backend/target/flags/cache state; OFF/ON same normalized output; counters actually exercised | Stale binary or disabled/broken sampler is rejected, not counted as a valid run |
| CP-02: sorted uniqueness | Empty/singleton, exact duplicate, same tuple/different payload, different units/scopes/end spans, prefix-like fields, several duplicate groups; byte/diagnostic parity | Reinstate old scan: scaling counter exceeds the linear comparison budget |
| CP-03: scalar artifact sort | Same stable byte ordering and duplicate behavior on sorted/reverse/repeated/Unicode rows; no key-wrapper population for these call sites | Reintroduce identity decoration: allocation/decoration obligation fails; general sort_by still evaluates keys once |
| CP-04: canonical dependency graph | Same-named definitions in different units/scopes; receiver/bare/qualified calls; function values; invalidated IR; no semantic lookup by native name | Remove/alter resolver identity or change IR revision: stale index cannot license a result |
| CP-05: carried proof worklist | Compare settled facts with a reference solver; self/mutual recursion, bad external entry, closed unreachable cycle, no calls, retaining/escaping/unknown use; generated-program behavior unchanged | Drop one invalidating dependency or publish an unfinished optimistic result: negative fixture fails |
| CP-06: work bounds | Count structure visits, parameter evaluations, retractions, edges; vary candidate count independently of program bodies | Restore whole-body search per candidate: work-count regression fails even on a fast machine |
| CP-07: ownership and sugar | Canonical sugar variants; known/unknown reducer; unique and aliased outer/nested storage; branches/loops/retention; both emitters; safe fallback parity | Withdraw/tamper with required authorization: invalid transfer/reuse is rejected; authorized cases also correct with runtime COW disabled |
| CP-08: lifetime/publication | Last-consumer release plus later wrapper/diagnostic consumers; no use-after-free or leaked root; empty/nonempty exact bytes; failed publication leaves prior artifact intact | Premature drop, retained dead root, or failure before publish is detected by behavioral/lifetime checks |
| CP-09: end-to-end goals | Completed A/B workloads and N/2N/4N fixtures; wall and separate peak memory metrics; application correctness and runtime regression checks | Smaller inputs, different optimization level, skipped analysis, hidden Stage0 fallback, or a raised memory cap cannot satisfy the original acceptance record |

For each gate record the implementation path, runner integration, source/executable hashes, command, RED result, GREEN result, and withdrawal result. Existing `test/gate_phase_profile.sh` and ownership/spec suites are foundations to extend, not proof that these new obligations already pass.

## 5. Measurement protocol

Use fixed input bytes and an identified post-index compiler. Do not mix the compiler used to build the tested executable with the executable doing the measured work. Record both where relevant. Separate prerequisite rebuilding from steady compilation; separate cold and warm cache policies.

Use paired/interleaved baseline and candidate trials on a quiet machine, identical settings and guards. Aim for at least five completed pairs when practical; choose a small safe fixture first instead of launching ten huge builds. Keep raw samples and report median plus spread. A single before/after run is diagnostic, not a demonstrated 50% win.

Record wall time, total CPU time, process-tree RSS, physical footprint where available, phase durations, allocation/copy/reuse evidence, and compiler output identity. Do not sum unrelated phase peaks to manufacture a global peak, or claim that high CPU utilization alone is pathological. Check representative generated-program runtime as well: disabling useful compilation analysis can improve compile time while making every generated program worse.

A phase's contribution bounds its possible effect: `T_after/T_before = (1-p) + p/s`, where `p` is its measured old time fraction and `s` its speedup. A 3x improvement in a phase occupying 75% of the build yields a 50% total reduction; optimizing a 10% phase cannot do that. These are planning examples, not measurements of Hey.

Memory acceptance uses the live working set at the actual peak, not total allocated bytes alone. Preserve raw unrounded values; the existing 0.01/0.04 GB footprint numbers for a subsecond fixture have limited attribution value without their sampling details.

## 6. Landing and reporting

Keep P1, P2, and P3 isolated so effects can be attributed and reverted. Use the maintainer's fast-forward/cherry-pick discipline for implementation integration. Do not propagate unverified compiler changes merely because documentation or an abstract model passes.

Report separately: specified, implemented, tests passed, benchmark measured, integrated, and deployed. This contract is currently **specified**. No native compiler test or new performance measurement was run by its author; the local execution connections were unavailable during this review.
