# How Heyon Is Verified

> **The short answer:** Heyon does not ask you to trust a vague "verified" badge. Every verification claim names its **exact assurance level (`L0`–`L5` + Concurrency)**, separates **untrusted search** from **small trusted checkers**, locks specs against silent edits, and writes a machine-readable **Trust Base + Assumptions Ledger** into every receipt.
>
> Looking to verify *your own* Heyon app or package? Jump to [Verifying Your Apps](../developers/verifying-your-apps.md).

---

## 1. Why Most "Verified" Claims Fool People (The Three Gaps)

Suppose someone hands you a binary and says, *"Good news — it's formally verified!"*

Before you celebrate, there are **three completely different ways** that "verified" program can still fail in production:

```mermaid
flowchart LR
  H["Human Intent (What you actually want)"]
  S["Written Spec (Contracts, Laws, Theorems)"]
  P["Proof / Checker Verdict (Tests, MIR, SMT, Lean)"]
  B["Running Native Binary (Machine code + C PAL + OS)"]

  H -. "1. SPEC GAP: Spec is weak, vacuous, or gamed" .-> S
  S -. "2. PROOF GAP: Solver/checker bug or unproved paths" .-> P
  P -. "3. TRUST-BASE GAP: Compiler, runtime, or FFI misbehaves" .-> B
```

| Failure Mode | What Goes Wrong in Plain English | How Heyon Closes or Exposes It |
| --- | --- | --- |
| **1. Spec Gap** | The code matches the spec, *because the spec was too weak, contradictory ("vacuous"), or silently edited to make tests pass.* | **Dual-hash Spec Lock** (`specs/contracts.lock.json`), **built-in `vacuity_error`** checks, **MutDafny/IronSpec-style spec mutation testing (`12/12` kill score)**, and a loud **Axiom Ledger** (`Verify.assume(...)`). |
| **2. Proof Gap** | The prover or analyzer itself had a bug, skipped an edge case, or trusted a giant solver blindly. | **Untrusted search vs. trusted checker** (`HeyMirVerify`, `HeyCertCheck`), **deterministic Z3 `rlimit`** + negative controls, **zero-dependency 299-LOC certificate re-checking** (`solver_trust: none`), and **zero-`sorry` Lean 4 export**. |
| **3. Trust-Base Gap** | The proof was right about the source or IR, *but the compiler, LLVM, C runtime, FFI library, or bootstrap seed produced different machine behavior.* | **Stage 2 == Stage 3 self-hosted fixpoint**, **pure-core reference evaluator + 500-program differential fuzzer (`562/562`)**, **explicit TCB inventory**, and **downgraded receipts** whenever native FFI or unchecked assumptions are present. |

### Why AI-Assisted Coding Raises the Stakes

When an AI coding agent writes both the implementation *and* the tests or specs, the **Spec Gap** stops being an occasional human typo and becomes a predictable failure mode called **spec gaming**:

- Weakening a postcondition so buggy code turns green.
- Adding an impossible precondition (`x > 10 and x < 5`) so every trial vacuously passes.
- Slipping in an `assume` statement to silence a hard proof obligation.

> [!IMPORTANT]
> **Heyon's anti-gaming rule:** No code change can silently alter a locked specification, no vacuously empty contract or law can pass, and no `Verify.assume(...)` can ever produce an unqualified `checked` or `proved` receipt. Every assumption is surfaced in the receipt ledger and downgrades the verdict to `checked_with_assumptions` (or `proved_with_assumptions`).

---

## 2. The Graduated Assurance Ladder (`L0`–`L5` + Concurrency)

In Heyon, **"verified" is never a boolean.** You never say *"this module is verified"* without naming **which rung of the ladder** it reached and **which assumptions** remain.

```mermaid
flowchart BT
  L0["L0: Compiled & Tested (heyon test + sanitizers + MIR well-formedness)"]
  L1["L1: Executable Sidecar Contracts (Shapes + Caller/Callee Blame)"]
  L2["L2: Seeded Property Laws (Deterministic PRNG + Shrinking + Vacuity Guard)"]
  L3["L3: Static MIR No-Abort Proofs & Ratchets (HeyMirVerify, zero external solver)"]
  L4["L4: Deductive SMT Proofs & Checked Certificates (Z3 5.4.1 -> 299-LOC HeyCertCheck)"]
  L4C["L4 Concurrency: Bounded Model Checking + Seeded Fault Replay (552 states / 1,305 transitions)"]
  L5["L5: Foundational Machine-Checked Proofs (Zero-sorry Lean 4 Export)"]

  L0 --> L1 --> L2 --> L3 --> L4 --> L5
  L3 --> L4C
```

| Level | Command | What It Honestly Guarantees | What It Does **Not** Guarantee |
| --- | --- | --- | --- |
| **`L0`** | `heyon test`, `make sanitize-smoke` | Code compiles through `HeyMirVerify` well-formedness, unit tests pass, and ASan/TSan/UBSan find no memory/race errors on tested paths. | Does not rule out untested inputs or missing specs. |
| **`L1`** | `heyon verify contracts` | Named sidecar contracts (`given`, `requires`, `returns`, `ensures`) and structural record shapes hold on explicit cases, with clear `blame=caller` vs. `blame=callee` attribution. | Only checks the listed cases; not universal over all inputs. |
| **`L2`** | `heyon verify contracts --seed N --trials K` | Universal property laws (`Verify.law`) survive `K` deterministic generated inputs, reject vacuous generators (`vacuity_error`), and shrink any failure to a minimal counterexample. | Testing can falsify a bug with certainty, not prove its absence across infinite inputs. |
| **`L3`** | `heyon verify no-abort` | Authoritative `HeyMirVerify`-checked MIR proves specific implicit abort sites (`bounds`, `div_mod`, `nil`, `i64`) cannot fail on *any* input; TSV ratchets prevent regressions. | Sound but intentionally incomplete (`partial` is honest when unproved sites remain); does not check custom user postconditions yet. |
| **`L4`** | `heyon verify prove <file.hey>` / `--sidecar <spec.hey>` / `--flagship` + `heyon verify harden --check-certs --validate-llvm` | SMT solver (Z3 5.4.1, deterministic `rlimit`) automatically translates compiled MIR `div_mod`/`i64` obligations (`L4-auto-ir`), developer-authored sidecar `requires`/`ensures`/`law` contracts (`L4-sidecar-vc`), and `10/10` MIR → LLVM lowering templates (`--validate-llvm`, `QF_BV`) into SMT-LIB VCs; Farkas proof certificates are independently re-checked by `HeyCertCheck.hey` (`solver_trust: none`). | Floating-point (`D76-a`), unannotated loops, strings/dynamic maps, and native FFI are honestly reported as `unknown` rather than assumed. |
| **`L4` (Concurrency)** | `heyon verify protocol --jobs --lock-order --simulate` & `HEY_SCHED_SEED` | Exhaustive bounded BFS model checking over Jobs (`552` states / `1,305` transitions) and two-resource lock-ordering (`--lock-order`, `16` states, deadlock witness on inverted `B→A`) + bit-identical seeded fault-injection simulation + **live runtime deterministic actor scheduler (`HEY_SCHED_SEED` / `HEY_SCHED_TRACE`)**. | Model checker verifies bounded protocol state spaces; live runtime seed replays actor scheduling deterministically rather than exhaustively proving all OS thread interleavings. |
| **`L5`** | `heyon verify harden --export-lean proofs/HeyIntRanges.lean` | Critical compiler mathematics (`HeyIntRanges` soundness) are exported and committed to `proofs/HeyIntRanges.lean` with **zero `sorry`** and **zero custom `axiom`**, audited for the minimal Lean 4 kernel. | Covers foundational compiler math, not full end-to-end LLVM machine code generation. |

> [!NOTE]
> Notice the numbering shift between early design notes and the live CLI: in `docs/humans/design/heyon-verification-trust-base.md`, MIR invariants were discussed alongside early `L1`–`L5` drafts; in the live `heyon verify` CLI, **app developers climb `L1` (contracts) -> `L2` (property laws) -> `L3` (MIR no-abort proofs & ratchets) -> `L4` (SMT + certificates & concurrency) -> `L5` (Lean 4)** with zero external solver required for `L1`–`L3`.

---

## 3. How Heyon Verifies Its Own Compiler & Toolchain

A compiler that verifies your code is only as trustworthy as the checks on the compiler itself. Heyon combines **five interlocking verification layers** inside its own build and assurance suite.

### Layer 1: Self-Hosted Stage 2 == Stage 3 Fixed Point

Heyon compiles itself (`stdlib/Hey*.hey` -> Typed HIR -> Verified SSA-MIR -> LLVM IR -> native binary). During bootstrap:

1. A cold-start C11 driver (`bootstrap.c`, 1,089 LOC) decompresses and SHA-256-verifies the committed C seed (`seed/SHA256SUMS`) to build the Stage 1 compiler.
2. Stage 1 compiles Heyon's own compiler source into **Stage 2** and emits its LLVM IR (`first_ll`).
3. Stage 2 compiles the *exact same* compiler source into **Stage 3** and emits its LLVM IR (`second_ll`).
4. By default (`HEY_BUILD_VERIFY_FIXPOINT=1`), the build hashes both LLVM IR outputs and **deletes non-fixpoint artifacts** unless `SHA-256(first_ll) == SHA-256(second_ll)` (`fixpoint=verified`).

> [!WARNING]
> **Honest "Trusting Trust" caveat & Diverse Double-Compiling (DDC):** Stage 2 == Stage 3 proves **determinism and build reproducibility** — it guarantees the compiler is not drifting from itself. Following Ken Thompson's classic *Reflections on Trusting Trust*, a single-compiler fixed point alone does not rule out a self-reproducing trojan in the host C compiler. In `v0.1.15`, Heyon mitigates this two ways: keeping its certificate checker (`HeyCertCheck.hey`, 299 LOC) tiny and independently auditable, and running **David A. Wheeler Diverse Double-Compiling (`heyon verify harden --ddc`)** across two independent host C compilers (e.g., Apple clang 21.0.0 vs. Homebrew clang 23.1.6) to verify byte-identical LLVM IR output.

### Layer 2: Untrusted Analysis vs. Independent Trusted MIR Checker

Inspired by Lean and CompCert, Heyon splits its middle-end into **big, clever, untrusted producers** and a **separate, trusted checker** that refuses to take their word for anything:

```mermaid
flowchart LR
  subgraph UNTRUSTED["Untrusted Producers (Bugs cause rejection, not false proofs)"]
    F["HeyMirFacts.hey (4,187 LOC): Interval & fact discovery"]
    O["HeyMirOwnership.hey (5,205 LOC): Perceus RC, borrows & regions"]
    P["HeyMirPhysical / Liveness / ABI heuristics"]
  end

  subgraph TRUSTED["Independent Trusted Gate"]
    V["HeyMirVerify.hey (6,633 LOC baseline): Independently re-derives dominance, ranges, credits & proofs"]
    R["HeyIntRanges.hey (307 LOC baseline): Shared i64 interval algebra (proved at L4 + certs + L5!)"]
  end

  E["HeyMirLlvm.hey (LLVM IR emission)"]

  F --> P --> O --> V
  R --> V
  V -->|"Only verified MIR passes"| E
```

Every backend (`HeyMirLlvm.hey`, `HeyMirC.hey`, `tools/hey_repl.hey`, `tools/hey_selfc_pipeline.hey`) calls `HeyMirVerify.verify_module` as a **mandatory gate**. When the analysis passes claim an operation is safe to run unboxed or without a runtime abort guard, `HeyMirVerify` demands and independently validates an explicit **closed numeric MIR proof token**:

| Proof Token (`HeyIr.PROOF_*`) | What It Proves About the MIR Operation | Why It Matters |
| --- | --- | --- |
| `PROOF_BOUNDS_SAFE` | Fixed-length array/bytes literals (`OP_ARRAY` or `OP_ARRAY_SEED` + `OP_CONTAINER_PUSH` chains) or dominating `idx < len(arr)` guards with non-negative `i64` index prove indexing cannot trap out of bounds (`OP_INDEX` / `OP_BORROW_INDEX`). | Discharges array/bytes bounds obligations statically, is independently re-verified by `HeyMirVerify`, and lowers to unchecked inline LLVM loads (`llvm_try_dense_arr_unchecked` + `llvm.assume`) on dense arrays. |
| `PROOF_NON_NIL_FIELD` | Static record-key definitions (`OP_RECORD` / `OP_CONTAINER_PUT` chains) or dominating `has?(obj, key)` guards prove plain dynamic field reads (`OP_PROPERTY_READ` / `OP_BORROW_FIELD`) cannot trap on nil or missing keys. | Discharges non-nil field obligations statically and is independently re-verified by `HeyMirVerify` (including `OP_REUSE`-rewritten record chains). |
| `PROOF_INT_DIVIDE_SAFE` | Divisor interval strictly excludes `0`, and `(INT64_MIN / -1)` overflow is impossible. | Eliminates implicit division-by-zero and signed-division overflow traps safely (**3.57×** speedup on division-heavy loops). |
| `PROOF_INT_MODULO_SAFE` | Divisor interval strictly excludes `0`, and `(INT64_MIN % -1)` overflow is impossible. | Eliminates implicit modulo abort guards safely. |
| `PROOF_INT_OP_RANGE` | Arithmetic operand ranges guarantee the exact mathematical result stays within `[INT64_MIN, INT64_MAX]`. | Justifies fast unboxed `i64` arithmetic with zero silent wraparound. |
| `PROOF_CANONICAL_INT_RANGE` | A value's canonical range lies strictly inside machine `i64` bounds across CFG paths. | Keeps values unboxed without risking BigInt promotion mismatch. |
| `PROOF_COUNTED_RANGE_I64` | A counted loop induction variable (`for i in lo..<hi`, step bounds) stays strictly within `i64`. | Enables zero-overflow counted loops and safe index reasoning. |
| `PROOF_PERCEUS_REUSE` | Reference-count uniqueness and borrow/region lifetimes guarantee a heap cell can be reused in place. | Prevents use-after-free while achieving near-C allocation speed. |

### Layer 3: Closing the `HeyIntRanges.hey` Shared Single-Point-of-Failure Gap

Look closely at the diagram above. Notice a subtle TCB danger that our Trust-Base audit caught early:

> **The shared-algebra trap:** Both `HeyMirFacts.hey` (the untrusted producer) and `HeyMirVerify.hey` (the trusted checker) import `stdlib/HeyIntRanges.hey` (`307 LOC` at baseline). If `HeyIntRanges.hey` had a subtle boundary bug — say in `INT64_MIN` negation, multiplication overflow, or shift bounds — **both producer and checker would agree on the wrong answer!**

Heyon closes that shared single point of failure with a **three-stage proof chain** so you don't even have to trust the SMT solver:

```mermaid
flowchart LR
  H["HeyIntRanges.hey (307 LOC baseline): Shared i64 interval algebra"]
  Z3["L4 SMT Search: Z3 5.4.1 (12/12 soundness theorems, deterministic rlimit)"]
  CC["L4 Certified Checker: HeyCertCheck.hey (299 LOC, zero dependencies, 20 Farkas certificates, solver_trust: none)"]
  LN["L5 Foundational Proof: HeyLeanExport.hey -> Lean 4 (zero sorry, zero custom axiom)"]

  H --> Z3
  Z3 -->|"Untrusted search oracle emits certificates"| CC
  H -->|"Verified directly against Lean 4 kernel"| LN
```

1. **L4 SMT Proofs (`heyon verify prove --flagship`):** Z3 5.4.1 proves **12/12** soundness obligations over mathematical integers $\mathbb{Z}$ for `HeyIntRanges.hey` (plus flagship termination/order suites for `NumberTheory.hey`, pure JSON parsing, and `Packages.hey` semver/resolver termination), using a **deterministic resource limit (`--rlimit`)** instead of flaky wall-clock timeouts and a **content-addressed proof cache** (`build/verify/proof-cache`). Negative controls confirm Z3 returns `falsified` + counterexample on deliberate unsound mutations and `vacuous` on contradictory premises.
2. **L4 Independent Certificate Checking (`heyon verify harden --check-certs`):** Instead of keeping Z3 inside the TCB forever, Heyon emits **20 Farkas linear-arithmetic proof certificates** (`heyon-proof-cert-v1`) and checks every one from scratch in **`stdlib/HeyCertCheck.hey` — 299 LOC of pure, zero-dependency Heyon**. Receipts record **`solver_trust: "none"`**. Tampered certificates fail closed under built-in negative controls.
3. **L5 Foundational Lean 4 Export (`heyon verify harden --export-lean FILE`):** `stdlib/HeyLeanExport.hey` exports the `HeyIntRanges` soundness theorems to standalone **Lean 4** and audits the output for **zero `sorry`** and **zero custom `axiom`**, grounding the interval algebra in Lean's small foundational kernel.

### Layer 4: Differential Semantics, Spec Mutation & Concurrency Model Checking

Proofs over one layer can still miss mismatches *between* layers or weak specs. Heyon tests those seams directly via `heyon verify harden` and `heyon verify protocol`:

| Assurance Engine | Command | What It Checks | Measured Result |
| --- | --- | --- | --- |
| **Pure-Core Reference Evaluator & Differential Fuzzer** | `heyon verify harden --diff-eval --fuzz 500` | Runs an independent small-step reference interpreter (matching [design/heyon-core-semantics.md](design/heyon-core-semantics.md)) side-by-side against compiled native Heyon binaries on values **and** defined aborts across deterministic suites plus seeded randomized programs. | **`62/62` curated + `500/500` seeded fuzz = `562/562` exact matches** (`1,000/1,000` across two seeds, values + defined aborts). |
| **MutDafny / IronSpec Spec Mutation** | `heyon verify harden --spec-mutate` | Injects deliberate bugs into verified targets and runs IronSpec-style sanity checks to verify specs actually *catch* bugs rather than passing vacuously. | **`12/12` mutants killed (`100%` kill score)**. |
| **Bounded Jobs Model Checker & Live Seeded Scheduler** | `heyon verify protocol --jobs --simulate` & `HEY_SCHED_SEED=<u64> HEY_SCHED_TRACE=trace.jsonl` | Exhaustive breadth-first state-space exploration of the Jobs protocol + seeded fault-injection simulation + opt-in zero-overhead deterministic actor scheduling & JSONL trace recording in compiled native binaries (`runtime/hey_rt_actors.c`). | **`552` states / `1,305` transitions** + **20/20 byte-identical live native multi-actor trace replays** (`+192 B` binary delta, `0%` overhead when unset). |

---

## 4. Honest Trusted Computing Base (TCB) Summary

A formal verification claim is always conditional: *"If every component in the TCB obeys its contract, then the stated property holds."*

For the complete line-by-line inventory (measured at `v0.1.14`, commit `3071f91`, with owners and failure modes), read the full audit in [Heyon Verification Trust-Base (TCB)](design/heyon-verification-trust-base.md) and the formal operational semantics in [Heyon Core Semantics](design/heyon-core-semantics.md).

Here is the plain-English summary of what is **outside** vs. **inside** the TCB today:

| Boundary | Components | Why It Sits Here |
| --- | --- | --- |
| **Outside the TCB (Untrusted)** | `HeyMirFacts.hey` (4,187 LOC), `HeyMirOwnership.hey` (5,205 LOC), physical/ABI planning hints, AI/human contract synthesizers, and **Z3** whenever `HeyCertCheck.hey` checks the certificate (`solver_trust: none`). | A bug here causes a rejected compile or a failed check — **not** a silent false `proved` claim. |
| **Small Audited Verification Core (Trusted)** | `HeyIntRanges.hey` (307 LOC baseline — proved at L4 + certs + L5), `HeyCertCheck.hey` (299 LOC), `HeyMirVerify.hey` (6,633 LOC baseline), `Verify.hey` (969 LOC), `hey_verify.hey` spec-lock & receipt hashers, and the Lean 4 kernel (`L5`). | Kept small, deterministic, fail-closed, and negative-control tested. |
| **Compiler & Execution Base (Trusted, Actively Shrinking)** | Frontend (lexer, parser, resolver, HIR typing), `HeyMirLowering.hey`, `HeyMirLlvm.hey` (11,888 LOC), upstream LLVM (`opt`/`llc`/`lld`), C OS PAL & runtime (`runtime/`), and C11 `bootstrap.c` + `seed/`. | Mitigated by Stage 2 == Stage 3 fixpoint, `62/62` differential evaluation, ABI hashing (`HEY_STDLIB_ARCHIVE_ABI_ID`), sanitizers, and pure-Heyon runtime migration. |
| **Disclosed External Assumptions (`*_with_assumptions`)** | Any `Verify.assume(...)`, 3rd-party `Native` C/Rust extensions (`hey.native.lock.json`), GPU kernels (`@gpu`), OS kernel, and CPU hardware. | Never hidden: any loaded assumption or native extension downgrades the receipt and is listed explicitly in the Assumption Ledger. |

---

## 5. Transparent Status: Verified Today vs. Roadmap

We keep a sharp line between what runs in `heyon verify` **today** and what is **planned next**:

| Capability | Status | Today's Reality / Next Milestone |
| --- | --- | --- |
| Sidecar `L1` contracts, `Verify.t_record` shapes, caller/callee blame | **Verified Today** | Ships in `stdlib/Verify.hey` + `heyon verify contracts`. Zero annotations in `app/` or `src/`. |
| `L2` seeded property laws, shrinking, vacuity guard, spec lock & axiom ledger | **Verified Today** | Ships in `heyon verify contracts --check-lock` & `heyon verify lock --write`. |
| `L3` authoritative MIR no-abort analyzer & TSV regression ratchets | **Verified Today (`v0.1.15`)** | Ships in `heyon verify no-abort --ratchet ... --check` with all 8 MIR proof tokens (`PROOF_BOUNDS_SAFE` + unchecked LLVM loads, `PROOF_NON_NIL_FIELD`, `PROOF_INT_DIVIDE_SAFE`, `PROOF_INT_MODULO_SAFE`, `PROOF_INT_OP_RANGE`, `PROOF_CANONICAL_INT_RANGE`, `PROOF_COUNTED_RANGE_I64`, `PROOF_PERCEUS_REUSE`), discharging `1,676 / 10,595` (`15.8%`) across 15 stdlib modules. |
| `L4` automatic compiled-IR & general sidecar HIR/MIR -> Z3 SMT prover + flagship theorem suites | **Verified Today (`v0.1.15`)** | Ships in `heyon verify prove <file.hey>` (`L4-auto-ir`), `heyon verify prove --sidecar <specs/*_contracts.hey>` (`L4-sidecar-vc`, zero source regexes, vacuity + counterexample checks, honest `unknown` for float `D76-a` & unannotated loops), and `heyon verify prove --flagship` (`21/21`). |
| `L4` Alive2-style MIR -> LLVM translation validation & Diverse Double-Compiling (DDC) | **Verified Today (`v0.1.15`)** | Ships in `heyon verify harden --validate-llvm` (Z3 `QF_BV` proving `10/10` real lowering templates from compiled `.mir.json` + `.ll` and killing `4/4` negative controls) and `heyon verify harden --ddc` (byte-identical LLVM IR across independent C compilers). |
| `L4` zero-dependency Farkas certificate checker (`HeyCertCheck.hey`, 299 LOC) | **Verified Today (`v0.1.15`)** | Ships in `heyon verify harden --check-certs` (`20` Farkas certificates, `solver_trust: none`). |
| `L5` zero-`sorry` Lean 4 proof artifact for `HeyIntRanges` | **Verified Today (`v0.1.15`)** | Ships in `heyon verify harden --export-lean FILE` and committed `proofs/HeyIntRanges.lean` (`7/7` theorems, `0` sorry, `0` axioms). |
| Differential fuzzer (`562/562`), spec mutation (`12/12`), bounded Jobs + `--lock-order` model checker, `18`-control `HMR-001` gate, and live `HEY_SCHED_SEED` runtime scheduler | **Verified Today (`v0.1.15`)** | Ships in `heyon verify harden --all --fuzz 500`, `heyon verify protocol --jobs --lock-order --simulate`, `test/verify_formal_gauntlet_hmr_test.rb`, and `HEY_SCHED_SEED` / `HEY_SCHED_TRACE` in `runtime/hey_rt_actors.c`, bundled as standalone native binaries in `~/.heyon`. |
| **Sidecar-shape-driven interprocedural `PROOF_NON_NIL_FIELD` & loop invariants** | **Roadmap** | Extends `PROOF_NON_NIL_FIELD` to interprocedural `Verify.t_record` shapes and adds loop-invariant support for `L4-sidecar-vc` to push L3/L4 coverage even higher. |

---

## Further Reading

- **Developer Cookbook:** [Verifying Your Apps](../developers/verifying-your-apps.md) — step-by-step guide to adding `L1`–`L4` verification to any Heyon or `hey_waypost` project.
- **Full TCB Audit:** [Heyon Verification Trust-Base (TCB)](design/heyon-verification-trust-base.md)
- **Operational Semantics:** [Heyon Core Semantics](design/heyon-core-semantics.md)
- **Sidecar Contract Design:** [Heyon Sidecar Contracts Proposal](design/heyon-sidecar-contracts-proposal.md)
- **Compiler Architecture:** [Compiler Pipeline](compiler-pipeline.md)
