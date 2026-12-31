# Verifying Your Apps

> **The core idea:** Your production `app/` and `src/` `.hey` files stay **100% untouched and annotation-free**. Every contract, data shape, property law, and regression ratchet lives in **sidecar files** (`specs/*_contracts.hey`, `specs/contracts.lock.json`, and `specs/l3_no_abort_ratchet.tsv`).
>
> Want to see how Heyon verifies its *own* compiler, interval algebra, and Trust Base? Read [How Heyon Is Verified](../humans/how-heyon-is-verified.md).

---

## The Mental Model: Sidecar Verification in One Picture

You don't sprinkle ugly proof annotations into your business logic. Instead, you keep your application code clean, write ordinary Heyon sidecars next to it, and climb Heyon's verification ladder one step at a time:

```mermaid
flowchart LR
  APP["Your App Code (app/ & src/*.hey): 100% untouched, zero proof annotations"]
  SPEC["Sidecar Contracts (specs/*_contracts.hey): Shapes + L1 contracts + L2 property laws"]
  LOCK["Spec Lock (specs/contracts.lock.json): Dual-hash anti-gaming seal"]
  MIR["Authoritative MIR (heyon verify no-abort): L3 static safety + TSV ratchet"]
  REC["Receipts (heyon-verify-receipt-v1 JSON): Level, status, hashes & assumptions ledger"]

  APP --> SPEC
  SPEC --> LOCK
  LOCK -->|"heyon verify contracts --check-lock"| REC
  APP --> MIR
  MIR -->|"heyon verify no-abort --ratchet ... --check"| REC
```

| Step | What You Add | Command | External Solver Needed? |
| --- | --- | --- | --- |
| **1. Contracts & Shapes (`L1`)** | `Verify.t_record` + `Verify.contract` in `specs/*_contracts.hey` | `heyon verify contracts` | None |
| **2. Property Laws (`L2`)** | `Verify.law` in the same sidecar file | `heyon verify contracts --seed 20261229 --trials 100` | None |
| **3. Anti-Gaming Lock** | `specs/contracts.lock.json` + optional `Verify.assume` | `heyon verify lock --write` / `--check-lock` | None |
| **4. No-Abort Ratchet (`L3`)** | `specs/l3_no_abort_ratchet.tsv` | `heyon verify no-abort src/ --ratchet specs/l3_no_abort_ratchet.tsv --check` | None |
| **5. Prover, Protocols & Hardening (`L4`/`L5`)** | Toolchain flagship proofs, Jobs model check & hardening | `heyon verify prove` / `protocol` / `harden` | Optional Z3 for `prove` only |

---

## Step 1 (`L1`) — Contracts & Shapes With Clear Blame

In Heyon, **one structural shape definition powers both `L1` runtime validation and `L2` automatic input generation & shrinking.** You write the shape once using `stdlib:Verify`.

### Available Shape Builders (`stdlib:Verify`)

| Shape Builder | Matches & Generates |
| --- | --- |
| `Verify.t_any()`, `Verify.t_nil()`, `Verify.t_bool()` | Any value, `nil`, or boolean |
| `Verify.t_int()`, `Verify.t_int_range(lo, hi)` | Integer or bounded integer in `[lo, hi]` |
| `Verify.t_string()`, `Verify.t_string_nonempty()`, `Verify.t_string_bounded(min_len, max_len)` | Strings with optional length bounds |
| `Verify.t_literal(val)`, `Verify.t_optional(inner)`, `Verify.t_one_of(name, options)` | Exact literal, `nil`-or-shape, or tagged union |
| `Verify.t_array(elem, min_len = 0, max_len = nil)` | Arrays with element shape and length bounds |
| `Verify.t_record(name, fields, exact = false, invariant = nil, generator = nil)` | Object/record with field shapes, optional strict keys (`exact`), and cross-field `invariant` |
| `Verify.t_predicate(name, pred)` | Custom boolean predicate check |

### Example: Reusable `t_record` Shape + `Verify.contract`

Suppose you have an untouched module `src/billing.hey` exposing `Billing.apply_discount(order, pct)`. Put its sidecar in `specs/billing_contracts.hey`:

```heyon
import 'stdlib:Verify'
import '../src/billing.hey'

# Reusable record shape with a cross-field invariant:
# discount_cents can never exceed subtotal_cents.
private fn order_invariant(rec)
  return rec.discount_cents <= rec.subtotal_cents
end

private fn order_shape()
  return Verify.t_record(
    'Order',
    {
      subtotal_cents: Verify.t_int_range(0, 1000000),
      discount_cents: Verify.t_int_range(0, 1000000),
      currency: Verify.t_one_of('Currency', [Verify.t_literal('USD'), Verify.t_literal('EUR')])
    },
    true,
    order_invariant
  )
end

private fn apply_discount_requires(a)
  # a = [order, pct]
  return a[1] >= 0 and a[1] <= 50
end

private fn apply_discount_target(a)
  return Billing.apply_discount(a[0], a[1])
end

private fn apply_discount_ensures(a, result)
  let original = a[0]
  return result.subtotal_cents == original.subtotal_cents and
         result.discount_cents >= original.discount_cents
end

program
  let items = [
    Verify.contract({
      name: 'Billing.apply_discount preserves subtotal and never exceeds subtotal_cents',
      given: [order_shape(), Verify.t_int_range(0, 50)],
      requires: apply_discount_requires,
      target: apply_discount_target,
      returns: order_shape(),
      ensures: apply_discount_ensures,
      cases: [
        [{subtotal_cents: 10000, discount_cents: 0, currency: 'USD'}, 15],
        [{subtotal_cents: 5000, discount_cents: 500, currency: 'EUR'}, 0],
        [{subtotal_cents: 0, discount_cents: 0, currency: 'USD'}, 50]
      ]
    })
  ]

  Verify.run_suite('billing', items)
end
```

Run it:

```sh
heyon verify contracts
```

### Understanding Blame (`blame=caller` vs. `blame=callee`)

When a contract fails, `stdlib:Verify` tells you **who broke the deal** instead of dumping a generic assertion error:

| What Failed | Blame Assigned | Plain-English Meaning |
| --- | --- | --- |
| `given` shape violation, arity mismatch, or `requires(a)` returned `false` | **`blame=caller`** | Your test case or caller passed bad inputs before the target function even ran. |
| `returns` shape violation or `ensures(a, result)` returned `false` | **`blame=callee`** | Inputs were valid, and the target function returned a broken result. |
| `cases: []` (0 cases) | **`blame=spec`** | `vacuity_error`: an empty contract is never allowed to pass silently! |

---

## Step 2 (`L2`) — Seeded Property Laws & Automatic Shrinking

Hand-written cases catch bugs you already thought of. **`Verify.law` catches bugs you forgot to imagine** by generating deterministic inputs from your `given` shapes, checking optional `where` guards, and testing `expect(a)`.

### A Real-World Bug Caught in `hey_waypost`

Here is an authentic sidecar contract and property law from `hey_waypost/specs/formal_contracts.hey` protecting token signing and verification:

```heyon
import 'stdlib:Verify'
import '../security.hey'

private fn l2_sign_verify_roundtrip(a)
  let payload = a[0]
  let secret = a[1]
  let signed = WaypostSecurity.sign_token(payload, secret)
  if !signed.ok
    return false
  end
  let verified = WaypostSecurity.verify_token(signed.value, secret)
  let wrong = WaypostSecurity.verify_token(signed.value, secret + '_wrong')
  let tampered = WaypostSecurity.verify_token(signed.value + 'x', secret)
  return verified.ok and verified.value == payload and !wrong.ok and !tampered.ok
end

program
  let items = [
    Verify.law({
      name: 'WaypostSecurity.sign_token/verify_token round-trip and tamper resistance',
      given: [Verify.t_string_nonempty(), Verify.t_string_nonempty()],
      expect: l2_sign_verify_roundtrip
    })
  ]

  Verify.run_suite('hey_waypost', items)
end
```

> [!TIP]
> **The real `sign_token("", secret)` story:** When `hey_waypost`'s first draft of this law used `Verify.t_string()`, `heyon verify contracts` immediately falsified the round-trip law on a random multi-character input — and **automatically shrank the counterexample down to `["", "q"]` in 3 shrink steps!** That exposed a real bug in `WaypostSecurity`: `sign_token("", secret)` succeeded while `verify_token` rejected an empty payload. Because shrinking reduced the failure to `["", "q"]` and printed `--seed`, the bug was fixed directly in `hey_waypost/security.hey` (`verify_token` now accepts valid signed empty payloads) and locked permanently in `specs/formal_contracts.hey` so it can never regress.

### Controlling Determinism & Replaying Failures

```sh
# Run 250 trials per law with an explicit seed
heyon verify contracts specs/ --seed 20261229 --trials 250
```

If a law fails on trial 47, `heyon verify` prints:

- `blame=callee`
- The exact `--seed` to replay deterministically on any machine or CI runner
- `minimal=... (shrink=N)` showing the smallest failing input

### Built-In Vacuity Protection (`vacuity_error`)

What if your `where` filter or record `invariant` is impossible (e.g., `x > 10 and x < 5`) so zero valid inputs are ever generated?

`stdlib:Verify` tries up to `max(trials * 10, 50)` attempts. If `valid_count == 0`, the law **fails hard** with:

```text
FAIL [L2 law blame=spec] my_law: vacuity_error: 0 generated inputs satisfied where/shape invariants across 1000 attempts
```

No vacuous law can ever turn green.

---

## Step 3 — Anti-Gaming Spec Lock & Axiom Ledger

Once your sidecar contracts and laws pass, **lock them** so neither an accidental edit nor an AI coding agent can silently weaken a spec to make broken code pass.

### Lock Your Specs (`specs/contracts.lock.json`)

```sh
heyon verify lock --write
```

This writes a canonical `heyon-contracts-lock-v1` JSON file recording **dual SHA-256 hashes** for every `*_contracts.hey` file:

1. `spec_sha256` — hash of the sidecar spec file itself.
2. `code_sha256` — hash of every imported target `.hey` file.
3. `axioms_ledger` — every `Verify.assume(...)` call found in the sidecar.

### Enforce the Lock in CI

```sh
heyon verify contracts --check-lock
```

If someone modifies, adds, or deletes a `*_contracts.hey` file without deliberately updating and reviewing `specs/contracts.lock.json`, CI **fails closed** before running a single check:

```text
heyon verify lock FAIL: spec_hash mismatch (contract modified without lock update): specs/billing_contracts.hey
```

### Being Honest About Assumptions (`Verify.assume`)

Sometimes a property depends on an external system you cannot verify inside Heyon (for example, a database uniqueness constraint or a hardware clock). Declare it explicitly in your `items` list instead of hiding it in a comment:

```heyon
Verify.assume(
  'db_unique_order_id',
  'PostgreSQL UNIQUE index on orders.id prevents duplicate primary keys',
  'payments-team'
)
```

Whenever **even one** `Verify.assume(...)` is present:

- It is recorded in both `specs/contracts.lock.json` (`axioms_ledger`) and the run receipt (`assumptions`).
- The overall status is automatically downgraded from `checked` to **`checked_with_assumptions`**.
- If you pass a 4th boolean runtime check (`Verify.assume(name, reason, owner, predicate_val)`) and it evaluates to `false`, the run fails immediately with `blame=spec`.

---

## Step 4 (`L3`) — Static MIR No-Abort Reports & Regression Ratchets

`L1` and `L2` execute your code on test inputs. **`L3` asks the Heyon compiler's own independent MIR verifier (`HeyMirVerify`) what it can prove statically for *all* inputs** — with zero external SMT solver.

Run `no-abort` on a file or directory:

```sh
heyon verify no-abort src/
```

Example output:

```text
heyon verify no-abort (L3): partial | proved=412/468 (88.0%) | unproved=56 | explicit_fail=4
  src/billing.hey: proved=148/152 (97.3%) [bounds 12/14, div_mod 8/8, nil 96/98, i64 32/32]
  src/router.hey: proved=264/316 (83.5%) [bounds 18/34, div_mod 4/4, nil 182/218, i64 60/60]
```

### How to Read the Four Categories

Every implicit abort site in verified MIR is classified by closed numeric opcode (never regex or string heuristics):

| Category | MIR Operations Inspected | What "Proved" Means |
| --- | --- | --- |
| **`bounds`** | Array/slice indexing & slicing (`PROOF_BOUNDS_SAFE` on `OP_INDEX`, `OP_BORROW_INDEX`, plus `OP_SLICE`, `OP_BORROW_SLICE`) | Fixed-length or dominating `idx < len(arr)` guard with non-negative `i64` index proves indexing cannot trap out of bounds. |
| **`div_mod`** | Integer `/` and `%` (`PROOF_INT_DIVIDE_SAFE`, `PROOF_INT_MODULO_SAFE`) | Divisor is statically non-zero and `(INT64_MIN / -1)` cannot occur. |
| **`nil`** | Property reads, field borrows, length (`OP_PROPERTY_READ`, `OP_BORROW_FIELD`, `OP_LENGTH`) | Receiver is statically non-nil and valid for the read. |
| **`i64`** | Arithmetic/unary/convert boundaries (`PROOF_INT_OP_RANGE`, `PROOF_CANONICAL_INT_RANGE`, `PROOF_COUNTED_RANGE_I64`) | Result fits strictly in machine `i64` with zero overflow/wraparound. |

*(Explicit `fail` statements are counted separately under `explicit_fail` — intentional error exits are never confused with accidental implicit traps.)*

### Lock a Regression Ratchet (`specs/l3_no_abort_ratchet.tsv`)

You don't need `100%` on day one to get huge safety value! Lock your current unproved counts into a tab-separated ratchet file:

```sh
# Record today's baseline ceiling
heyon verify no-abort src/ --ratchet specs/l3_no_abort_ratchet.tsv --write
```

Now enforce it in CI:

```sh
# Fail closed if ANY module's unproved count goes UP (or a new module isn't tracked)
heyon verify no-abort src/ --ratchet specs/l3_no_abort_ratchet.tsv --check
```

Why ratchets work so well in real engineering teams:

- **Zero churn:** Existing unproved sites don't block shipping today.
- **Zero backsliding:** If a refactor accidentally removes a zero-divisor guard or widens an integer range into an unproved overflow, CI immediately reports:
  `REGRESSION in src/billing.hey: unproved rose from 4 to 5`
- **One-way improvement:** Whenever you make code safer (or a new compiler release proves more sites), re-run `--write` to tighten the ceiling permanently.

*(Add `--all` if you also want stdlib functions included; by default `no-abort` focuses strictly on your application units.)*

---

## Step 5 (`L4`, Concurrency & Hardening) — Toolchain Assurance Commands

When you want to verify the compiler's own deductive math, concurrency protocol invariants, and assurance hardening locally or in release pipelines, `heyon verify` exposes three higher-assurance subcommands:

### 1. L4 SMT Deductive Prover (`heyon verify prove`)

Runs pinned **Z3** with a deterministic resource limit (`--rlimit`, default `500000` — never wall-clock timeouts) and a content-addressed proof cache (`build/verify/proof-cache`). You can run it **directly on any `.hey` file** (`L4-auto-ir`), **directly on developer-authored sidecar contracts/laws** (`--sidecar`, `L4-sidecar-vc` compiled straight from HIR/MIR with zero source regexes), or on the flagship compiler suites:

```sh
# Automatically prove compiled-IR obligations in any app or stdlib .hey file with Z3
heyon verify prove app/models/fourth_sundays.hey --receipt build/verify/l4-auto.receipt.json

# Prove developer-authored sidecar Verify.contract (requires/ensures) & Verify.law specs via HIR/MIR -> SMT
heyon verify prove --sidecar specs/billing_contracts.hey --receipt build/verify/l4-sidecar.receipt.json

# Prove all 3 flagship theorem suites (HeyIntRanges, NumberTheory/JSON, Packages semver/resolver)
heyon verify prove --flagship --receipt build/verify/l4-prove.receipt.json

# Verify negative controls (unsound mutations -> falsified + counterexample; contradictions -> vacuous)
heyon verify prove --negative-control
```

### 2. L4 Concurrency Protocol Checker & Deterministic Actor Replay (`heyon verify protocol` & `HEY_SCHED_SEED`)

Explores the Jobs protocol (`552` states / `1,305` transitions) and two-resource lock-ordering deadlock freedom (`--lock-order`, `16` states, `0` deadlocks on canonical `A→B` vs. 2-step deadlock witness on inverted `B→A`) via bounded breadth-first search, runs bit-identical seeded fault-injection simulation, validates recorded execution traces, and lets you **replay multi-actor schedules deterministically in any compiled Heyon binary** with zero overhead when unset:

```sh
# Bounded BFS model check (Jobs + lock-order deadlock check) + seeded fault simulation + trace save
heyon verify protocol --jobs --lock-order --simulate --seed 20261229 --steps 200 \
  --save-trace build/verify/jobs-trace.json \
  --receipt build/verify/l4-protocol.receipt.json

# Independently validate a recorded trace file against the protocol spec
heyon verify protocol --validate-trace build/verify/jobs-trace.json

# Confirm broken protocols and inverted lock orders are falsified and tampered traces are rejected
heyon verify protocol --negative-control

# Replay a live compiled Heyon multi-actor binary deterministically and record its turn trace
HEY_SCHED_SEED=20261229 HEY_SCHED_TRACE=build/verify/actor-turns.jsonl ./my_app
```

### 3. Phase 5 Assurance Hardening, Alive2 Validation & Diverse Double-Compiling (`heyon verify harden`)

Runs certificate checking, Lean 4 export, spec mutation, differential fuzzing, **Alive2-style MIR → LLVM translation validation (`--validate-llvm`, Z3 `QF_BV`)**, and **Diverse Double-Compiling (`--ddc`, cross-checking two independent C compilers for byte-identical LLVM IR)**:

```sh
# Run certificate checker (299-LOC HeyCertCheck, solver_trust: none), Lean 4 zero-sorry export audit,
# spec mutation (12/12), differential fuzzer (562/562), and Alive2 MIR->LLVM validation (10/10 + 4/4 neg)
heyon verify harden --all --fuzz 500 --receipt build/verify/l5-harden.receipt.json

# Run Alive2-style MIR -> LLVM bitvector translation validation standalone:
heyon verify harden --validate-llvm

# Run Diverse Double-Compiling across two distinct C compilers (e.g., Apple clang vs. Homebrew clang):
heyon verify harden --ddc

# Export the zero-sorry Lean 4 HeyIntRanges soundness proof directly:
heyon verify harden --export-lean proofs/HeyIntRanges.lean
```

---

## Step 6 — Reading `heyon-verify-receipt-v1` Receipts & Copy-Paste CI Recipe

Every `heyon verify` subcommand accepts `--receipt FILE` (and `--json`) to emit a canonical, content-addressed **`heyon-verify-receipt-v1`** JSON artifact you can archive in CI or sign with release checksums.

### Example `L1+L2` Receipt

```json
{
  "assumptions": [],
  "failed": 0,
  "files_count": 1,
  "heyon_version": "0.1.14",
  "level": "L1+L2",
  "lock_checked": true,
  "passed": 10,
  "schema": "heyon-verify-receipt-v1",
  "seed": "20261229",
  "spec_lock_sha256": "a4f8...9c12",
  "status": "checked",
  "suites": [
    {
      "file": "specs/formal_contracts.hey",
      "passed": 10,
      "failed": 0,
      "status": "checked"
    }
  ],
  "trials": "100"
}
```

Key fields to inspect in automation:

- **`level`**: Exact assurance rung (`L1+L2`, `L3`, `L4`, `L4-concurrency`, etc.).
- **`status`**: Honest verdict (`checked`, `checked_with_assumptions`, `partial`, `proved`, or `failed`).
- **`lock_checked`** & **`spec_lock_sha256`**: Proves the exact locked spec + target code hashes that were checked.
- **`assumptions`**: Non-empty whenever any `Verify.assume(...)` was used.

### Copy-Paste CI Verification Script (Any Heyon or `hey_waypost` App)

Drop this into your GitHub Actions workflow, Makefile, or local pre-release script:

```sh
#!/usr/bin/env sh
set -eu

mkdir -p build/verify

# 1. L0: Standard test suite
heyon test specs/

# 2. L1 + L2: Sidecar contracts & seeded property laws, with anti-gaming lock enforced
heyon verify contracts specs/ \
  --check-lock \
  --seed 20261229 \
  --trials 200 \
  --receipt build/verify/l1-l2-contracts.receipt.json

# 3. L3: Authoritative MIR no-abort check with regression ratchet
heyon verify no-abort src/ \
  --ratchet specs/l3_no_abort_ratchet.tsv \
  --check \
  --receipt build/verify/l3-no-abort.receipt.json
```

> [!TIP]
> **Workflow for intentional changes:**
> - Changed a contract in `specs/*_contracts.hey`? Run `heyon verify lock --write` and commit the diff to `specs/contracts.lock.json` so reviewers see the spec change explicitly.
> - Reduced unproved `L3` sites in `src/`? Run `heyon verify no-abort src/ --ratchet specs/l3_no_abort_ratchet.tsv --write` to lock in the improvement.

---

## Further Reading

- **How the Compiler Itself Is Verified:** [How Heyon Is Verified](../humans/how-heyon-is-verified.md)
- **Sidecar Contracts Architecture & Design:** [Heyon Sidecar Contracts Proposal](../humans/design/heyon-sidecar-contracts-proposal.md)
- **Full Trusted Computing Base Audit:** [Heyon Verification Trust-Base (TCB)](../humans/design/heyon-verification-trust-base.md)
- **Performance & Unboxed Arithmetic Tips:** [Idiomatic Speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md)
