# Sidecar Contract Syntax Proposal

- **Status:** Draft Proposal (Phase 0 — Design Only)
- **Target baseline:** Heyon `v0.1.14` (commit `3071f91`)
- **Scope:** Sidecar specification syntax, dynamic-record shapes, source-untouched loop targeting, anti-gaming spec-lock & axiom ledger, multi-engine lowering (L1–L5), and five worked examples against real Heyon modules.
- **Non-goals:** This document proposes no compiler, parser, runtime, or stdlib implementation changes yet, and introduces zero inline annotations to `.hey` source files.

---

## 1. Design Principles & Non-Negotiable Constraints

Heyon already has a settled type and testing architecture that formal verification must reinforce rather than contradict:

1. **Zero edits and zero annotations in `.hey` source files.**
   Per [13-language-reference.md](../../developers/13-language-reference.md#L248-L299) (*"Casts convey type, annotations do not"*), Heyon is fully typed in Typed HIR and MIR-SSA, while user-facing source deliberately omits `-> type` annotations. Contract specifications MUST NEVER require `-> type`, inline `@requires` comments, or loop labels inside `.hey` source files.
2. **Keep the source tree clean (Spec 1037 lesson).**
   The retired private-type experiment (`--types`, generating `stdlib/.hey_type_probe.hey/types.h` beside source files) was removed and locked out by [1037_private_type_experiment_removed_contract.hey](../../../specs/compiler/1037_private_type_experiment_removed_contract.hey) (`option=absent`, `sidecars=absent`, `source_tree_clean=true`, `reentry=measured-only`). Verification sidecars MUST therefore be:
   - **Human-authored source-controlled specs** living strictly under `specs/` (matching [ecosystem/hey_package_template/specs/main_spec.hey](../../../ecosystem/hey_package_template/specs/main_spec.hey)), NEVER hidden dotfiles or generated headers beside `src/*.hey` or `stdlib/*.hey`.
   - **Explicitly named** with the `*_contracts.hey` suffix:
     - Package projects: `specs/<module>_contracts.hey` importing `'../src/<module>.hey'`.
     - Standard library: `specs/contracts/<module>_contracts.hey` importing `'stdlib:<Module>'`.
   - **Generated verification outputs** (SMT-LIB2 queries, proof certificates, Lean 4 exports, L1 instrumented binaries) live exclusively under `build/verify/`.
3. **Zero keyword pollution in ordinary `.hey` programs.**
   Per [reserved-words.md](../../developers/reserved-words.md), Heyon's structural keyword list is deliberately small. Contract keywords (`shape`, `contract`, `internal`, `law`, `ghost`, `given`, `returns`, `requires`, `ensures`, `aborts_if`, `pure`, `modifies`, `loop`, `invariant`, `decreases`, `assume`, `forall`, `exists`, `implies`, `old`, `result`) are recognized **only** inside `*_contracts.hey` sidecar files. Existing `.hey` programs remain 100% source-compatible.
4. **One specification, five verification engines (L1–L5).**
   Users write one declarative sidecar. Tooling lowers the exact same AST across runtime contracts, seeded property tests, MIR no-abort proofs, SMT deductive proofs, and Lean 4 exports without duplicating specs.
5. **Respect the settled compiler pipeline.**
   Per [13-language-reference.md](../../developers/13-language-reference.md#L339-L345):
   `source -> tokens -> Core AST -> resolved names -> Typed HIR -> MIR-SSA -> HeyMirVerify -> LLVM SSA`.
   Contract sidecars attach **after name resolution and Typed HIR construction**, sharing the exact same resolved bindings and inferred HIR types. No downstream verifier may re-parse raw source to guess syntax or binding identity.

```mermaid
flowchart LR
  Src["Untouched Source (.hey)"] --> Front["Tokens -> Core AST -> Resolved Names -> Typed HIR"]
  Side["Sidecar (specs/*_contracts.hey)"] --> CFront["Contract Parser -> Resolved Contract HIR"]
  Front --> Join["Contract Binder + Spec-Lock Hasher"]
  CFront --> Join
  Join --> L1["L1: Runtime Blame Checks"]
  Join --> L2["L2: Seeded Property Tests (law)"]
  Join --> L3["L3: No-Abort Proofs (HeyMirFacts / HeyMirVerify)"]
  Join --> L4["L4: SMT Deductive Proofs (SMT-LIB2)"]
  Join --> L5["L5: Lean 4 Proof Export"]
```

---

## 2. File Layout & Multi-Engine Semantics (L1–L5)

### 2.1 File Layout Convention

Following `ecosystem/hey_package_template/specs/main_spec.hey`, contract sidecars sit alongside executable `*_spec.hey` files in `specs/`:

```text
my_package/
  hey-package.json
  src/
    account_ledger.hey        # 100% untouched, zero annotations
  specs/
    main_spec.hey             # existing stdout/exit spec
    account_ledger_contracts.hey  # sidecar shapes, contracts, laws
    contracts.lock.json       # spec-lock hashes + axiom ledger
```

Contract sidecars use standard Heyon `import` statements (`import '../src/account_ledger.hey'`, `import 'stdlib:HeyIntRanges'`). A sidecar file may also contain standard `spec '...' ... end` blocks if desired, or stay purely declarative (no `program` block required).

### 2.2 One Spec, Many Engines Matrix

| Construct | L1 Runtime Checks | L2 Seeded Property Tests | L3 No-Abort Proofs (`HeyMirFacts`) | L4 SMT Deductive Proofs | L5 Lean 4 Export |
|---|---|---|---|---|---|
| `shape S` | Compiled to executable membership check (`x is S`) with field-path diagnostics | Automatic structured value generator + shrinker derived from field types & invariants | Refines MIR value tags, array bounds, and `i64` ranges | Algebraic sort / predicate refinement axioms | Lean `structure` or `inductive` + invariant `Prop` |
| `given p: S` / `requires P` | Checked at callee entry; failure reports **caller blame** (`[contract_caller_blame]`) | Filters / constrains generated inputs | Seeds entry facts into `HeyMirFacts` (e.g., `fits_i64?`, `len(xs) > 0`) | Assumed precondition hypothesis in VC | Function theorem hypothesis |
| `returns S` / `ensures Q` | Checked at every return path; failure reports **callee blame** (`[contract_callee_blame]`) | Checked on every generated invocation | Propagates summary facts to callers | Proof obligation at function exit | Theorem conclusion |
| `aborts_if C` | Checked on `fail` / trap: abort when `not C` is **callee blame**; `aborts_if false` forbids all aborts | Confirms no unexpected `fail` / OOB / div-by-zero | Primary L3 target: proves every trap site (OOB index, div/mod 0, `fail`, `i64` narrow) is unreachable under `not C` | Proves all trap VCs are `unsat` under `not C` | Total function proof (`Except` avoided when `aborts_if false`) |
| `pure` | Debug check: forbids I/O, actor `send`, env/clock reads, or non-deterministic builtins | Enables safe shrinking & replay caching | Marks call side-effect-free for MIR summaries | Encoded as mathematical uninterpreted/defined function | Pure Lean `def` |
| `loop ... invariant I` | Checked at loop entry and after every iteration (**callee blame**) | Checked during property-test runs | Feeds inductive bounds into `HeyIntRanges` widening | Inductive VC: entry $\Rightarrow I$, $(I \land \text{guard}) \Rightarrow I'$ | Loop-as-recursion invariant lemma |
| `decreases E` | Checks `E >= 0` at entry and `E_next < E_prev` on back-edge / recursive call (**callee blame**) | Detects non-termination / measure regressions | Proves loop/recursion finiteness | Well-foundedness VC (`0 <= E_entry`, `E_next < E_entry`) | `termination_by` measure in Lean 4 |
| `law name` | Optional smoke check in test runner | Primary L2 engine: deterministic PRNG seed, N trials, delta-shrinking on counterexample | Uses L3 summaries to skip impossible trap branches | Discharged universally by SMT when within decidable fragment | Exported as `theorem name` |
| `ghost fn` | Executable in L1/L2 when finite/computable; erased in release builds | Used directly as oracle in L2 | Erased (never emitted to LLVM) | Defined as SMT-LIB2 `define-fun` / `define-fun-rec` | Exported as Lean `def` / `Prop` |
| `assume ...` | **Still asserted at runtime** unless marked `runtime: uncheckable` | Checked on all sampled inputs | Allowed only with ledger entry; taints receipt | Assumed axiom; taints proof receipt | Exported as `axiom` (audited) |

#### Blame Assignment Rule (L1)

L1 runtime instrumentation enforces strict contract blame:
- **Caller blame** (`[contract_caller_blame]`): A `given` or `requires` predicate evaluates to `false` at a call site. Diagnostics report the call-site file/line, the violated clause, and the offending argument (including the failing field path if a `shape` check failed).
- **Callee blame** (`[contract_callee_blame]`): All preconditions held, yet `returns`, `ensures`, `invariant`, `decreases`, `pure`, or `aborts_if` failed inside the target function. Diagnostics report the target function, failing clause, and return/loop state.
- **Zero overhead in release builds:** Ordinary `heyon build` emits zero contract instrumentation unless `--contracts=check` (or `heyon verify --level=1`) is requested.

---

## 3. Grammar & Concrete Syntax

### 3.1 Lexical & Structural Conventions

- Block-delimited with `end` (no `{ ... }` code blocks; `{ ... }` always denotes an object literal).
- Boolean operators match Heyon's readable spelling: `and`, `or`, `not`, plus sidecar-only `implies` (lowest precedence, right-associative: `A implies B implies C` parses as `A implies (B implies C)`).
- **No `->` arrows anywhere.** Parameter domains use `given x: Shape` and return domains use `returns Shape`, keeping contract headers visually aligned with untyped Heyon `fn` headers.
- Built-in primitive shape names mirror Heyon's runtime `type(...)` lattice and [HeyHirTypes.hey](../../../stdlib/HeyHirTypes.hey#L8-L55):
  - Scalars: `Nil`, `Bool`, `Int`, `Float`, `FiniteFloat`, `Str`, `Bytes`, `Any`
  - Collections: `Array<T>`, `Map<K, V>`, `Object`
  - Optional suffix: `T?` is sugar for `T | Nil`
  - Literal singleton shapes: `'schema'`, `'package'`, `0`, `true` (matches exact equality)
  - Union shapes: `A | B | C`

### 3.2 Complete EBNF Grammar

```ebnf
sidecar_file     ::= { import_decl | top_item } ;
top_item         ::= shape_decl
                   | ghost_fn_decl
                   | contract_decl
                   | law_decl
                   | spec_block ;                 (* existing Heyon spec '...' ... end *)

(* --- Record & Union Shapes --- *)
shape_decl       ::= 'shape' IDENT [ type_params ] '=' shape_expr
                   | 'shape' IDENT [ type_params ] [ 'exact' ] NEWLINE
                       { shape_member }
                     'end' ;
type_params      ::= '<' IDENT { ',' IDENT } '>' ;
shape_member     ::= field_decl
                   | 'invariant' expr NEWLINE ;
field_decl       ::= field_key [ '?' ] ':' shape_expr [ 'where' expr ] NEWLINE ;
field_key        ::= IDENT | STRING ;
shape_expr       ::= shape_atom { '|' shape_atom } ;
shape_atom       ::= IDENT [ '<' shape_expr { ',' shape_expr } '>' ] [ '?' ]
                   | LITERAL
                   | '(' shape_expr ')' ;

(* --- Ghost Specification Helpers --- *)
ghost_fn_decl    ::= 'ghost' 'fn' IDENT '(' [ param_list ] ')' NEWLINE
                       { ghost_stmt }
                     'end' ;
ghost_stmt       ::= 'let' pattern '=' expr NEWLINE
                   | 'if' expr NEWLINE { ghost_stmt }
                     { 'elsif' expr NEWLINE { ghost_stmt } }
                     [ 'else' NEWLINE { ghost_stmt } ]
                     'end' NEWLINE
                   | 'return' expr NEWLINE ;

(* --- Function Contracts --- *)
contract_decl    ::= [ 'internal' ] 'contract' target_ref '(' [ param_list ] ')' NEWLINE
                       { contract_clause }
                     'end' ;
target_ref       ::= IDENT [ '.' IDENT ] ;        (* e.g. HeyIntRanges.join or number_theory_sieve_scan *)
contract_clause  ::= 'pure' NEWLINE
                   | 'modifies' expr { ',' expr } NEWLINE
                   | 'given' typed_binding { ',' typed_binding } NEWLINE
                   | 'returns' shape_expr NEWLINE
                   | 'requires' expr NEWLINE
                   | 'ensures' expr NEWLINE
                   | 'aborts_if' expr NEWLINE
                   | 'decreases' expr { ',' expr } NEWLINE
                   | assume_block
                   | loop_block ;
typed_binding    ::= IDENT ':' shape_expr ;

(* --- Sidecar Loop Targeting --- *)
loop_block       ::= 'loop' loop_selector [ '#' INT ] NEWLINE
                       { loop_clause }
                     'end' NEWLINE ;
loop_selector    ::= 'while' expr
                   | 'for' pattern 'in' expr ;
loop_clause      ::= 'invariant' expr NEWLINE
                   | 'decreases' expr { ',' expr } NEWLINE
                   | assume_block
                   | loop_block ;                 (* nested loops follow AST nesting *)

(* --- Universal Laws (L2 / L4 / L5) --- *)
law_decl         ::= 'law' IDENT [ '(' law_attr { ',' law_attr } ')' ] NEWLINE
                       { 'forall' quant_binding { ',' quant_binding } [ 'where' expr ] NEWLINE }
                       { 'let' pattern '=' expr NEWLINE }
                       { 'requires' expr NEWLINE }
                       { 'assert' expr NEWLINE }
                     'end' ;
law_attr         ::= 'engines:' '[' IDENT { ',' IDENT } ']'
                   | 'samples:' INT
                   | 'max_depth:' INT ;
quant_binding    ::= IDENT ':' shape_expr [ 'in' expr ] ;

(* --- Audited Axioms --- *)
assume_block     ::= 'assume' IDENT NEWLINE
                       'predicate:' expr NEWLINE
                       'reason:' STRING NEWLINE
                       'owner:' STRING NEWLINE
                       [ 'runtime:' ( 'check' | 'uncheckable' ) NEWLINE ]
                       [ 'discharged_by:' STRING NEWLINE ]
                     'end' NEWLINE ;

(* --- Specification Expressions (Superset of Pure Heyon Expressions) --- *)
spec_expr        ::= expr                         (* pure Heyon expression *)
                   | spec_expr 'implies' spec_expr
                   | spec_expr 'is' shape_expr
                   | 'old' '(' expr ')'
                   | 'loop_entry' '(' expr ')'
                   | 'result'
                   | 'forall' quant_binding { ',' quant_binding } [ 'where' spec_expr ] ':' spec_expr
                   | 'exists' quant_binding { ',' quant_binding } [ 'where' spec_expr ] ':' spec_expr ;
```

### 3.3 Semantics of `decreases`

- A `decreases e1, e2, ...` tuple uses lexicographic well-founded ordering over non-negative integers (`Int >= 0`) and finite collections (`len(c)` when a collection is given, though explicit integer measures like `hi - lo` or `len(xs) - i` are preferred).
- **Loop obligation:** Whenever the loop guard holds on entry, every component of the measure must be `>= 0`; across every iteration body, the post-body tuple must be strictly smaller (`<`) lexicographically than the pre-body tuple.
- **Recursive obligation:** At function entry, the measure must be `>= 0`; at every self-recursive or mutually-recursive call site, the callee's measure must be strictly smaller than the caller's.

### 3.4 Public vs. `internal contract` Targeting

- `contract Module.fn_name(...)` targets a function declared in `Module`'s `exposes` surface (black-box contract visible to downstream callers).
- `internal contract helper_fn(...)` targets a module-private or file-local `private fn` within an imported source file belonging to the **same package or stdlib** (white-box verification, e.g., `number_theory_sieve_scan` or `packages_graph_search_candidates`). Downstream packages cannot write `internal contract` blocks against private helpers of a dependency; the contract binder rejects cross-package `internal contract` targets with `[contract_visibility_error]`.

---

## 4. Solving the Two Phase 0 Design Sub-Questions

### 4.1 Record Shapes in Sidecars (Decision §3e)

**The problem:** Heyon objects are dynamically-keyed immutable records (`{empty: false, min: lo, max: hi}`, `{kind: 'schema_error', path: ..., code: ...}`). Without source-level `struct` declarations or inline type annotations, an SMT or Lean backend sees only an opaque `Object` (`Map<Str, Value>`), making field-type reasoning, totality proofs, and property-test generation noisy or intractable.

**The solution: Sidecar `shape` blocks.** A `shape` declaration defines a structural refinement predicate over Heyon values entirely outside the source file:

```heyon
shape IntRange exact
  empty: Bool
  min: Int?
  max: Int?

  invariant empty implies (min == nil and max == nil)
  invariant (not empty and min != nil and max != nil) implies min <= max
end
```

How `shape` dissolves the dynamic-record problem cleanly across every engine:

1. **Open by default, `exact` when closed.**
   - By default, a `shape` specifies required fields (`field: Shape`) and optional fields (`field?: Shape`, meaning key absent or value matches `Shape`), allowing extra keys — matching Heyon's structural record style and `Schema.object(..., allow_extra: true)`.
   - Adding `exact` forbids undeclared keys (`keys(v)` is a subset of declared fields) — matching `Schema.object(..., allow_extra: false)` and compact compiler records like `HeyIntRanges` (`{empty, min, max}`) or `Result` (`{kind, ok, value, error, code}`).
2. **Inline field predicates + cross-field `invariant`s.**
   - Individual fields accept `where` clauses (e.g., `major: Int where major >= 0`) and literal tag matches (`kind: 'semver'`), unifying Heyon's ubiquitous `{kind: '...'}` discriminated-record idiom directly into the contract language.
   - Multi-field relationships live in `invariant` clauses (`balance_cents >= -limit_cents`).
3. **Recursive & union shapes.**
   - Algebraic data such as pure JSON values (`shape PureJson = Nil | Bool | Int | Str | Array<PureJson> | Map<Str, PureJson>`) express closed data subsets without altering Heyon's runtime representation.
4. **Uniform desugaring:**
   - `given x: S` desugars to `requires x is S`.
   - `returns S` desugars to `ensures result is S`.
   - In **L1**, `x is S` executes a generated predicate returning the exact failing field path (e.g., `left.min: expected Int?, got string` or `left: invariant failed (min <= max)`).
   - In **L2**, `S` drives a deterministic random generator + shrinker that synthesizes valid records directly (instead of blindly generating random maps and rejecting 99.9% of them).
   - In **L3/L4**, `x is S` lifts the object's known fields into typed SMT record projections (`select(x, "min")`) guarded by `has?(x, "min")`, letting SMT solvers discharge field arithmetic in `QF_LIA` / `AUFLIA` without dynamic tag explosion.
   - In **L5**, an `exact` shape exports as a Lean 4 `structure` with proof fields for its `invariant`s.

No `.hey` source file ever grows a `struct`, `type`, or `: Type` annotation.

---

### 4.2 Loop Targeting from Sidecars (Zero Source Edits)

**The problem:** Deductive verification (L4/L5) and bounds verification (L3) require attaching `invariant` and `decreases` clauses to `while` and `for` loops inside untouched `.hey` functions. How does a sidecar name a specific loop inside a function body without editing the source file?

#### Trade-off Comparison of the Three Candidate Designs

| Criterion | Option A: 1-Based Lexical Loop Index (`loop 1`, `loop 1.2`) | Option B: Structural Header Path + Spec-Lock Fingerprint (`loop while <cond>` + nesting + optional `#k`) | Option C: Named Anchor (`# @loop:name` comment or source label) |
|---|---|---|---|
| **Zero source edits?** | **Yes** | **Yes** | **No** — requires editing `.hey` source with anchor comments or labels |
| **Zero-source-dirt / Spec 1037 compliance** | Compliant | Compliant | Violates strict source/spec separation; invites inline-annotation creep |
| **Human readability in sidecar** | Poor — reader must count loops in source to know what `loop 3` means | **High** — `loop while candidate * candidate <= limit` is self-documenting | High |
| **Resilience to whitespace / comment / unrelated-statement edits** | High | **High** (matching operates on normalized resolved Core AST, ignoring trivia) | High |
| **Resilience to inserting a new unrelated loop earlier in the function** | **Catastrophic (silent misbinding!)** — `loop 2` silently binds to the old loop 1 or new loop | **Safe** — distinct header still binds uniquely; identical header triggers explicit ambiguity error until `#k` disambiguated | Safe |
| **Resilience to editing the loop condition itself** | Silently binds old invariant to mutated loop | **Fails loudly** with `[contract_loop_drift]` (desirable! A mutated loop guard *should* force invariant review) | Silently binds old invariant unless hashed |
| **Handles nested loops?** | Via dotted paths (`1.1`) — fragile if outer loops shift | **Naturally** via nested `loop ... end` blocks mirroring the function's AST | Requires naming every nested loop in source |
| **Handles two identical-header sibling loops?** | Implicit by index | Explicit `#1` / `#2` suffix required only when ambiguous | Requires distinct anchor names |

#### Recommendation: **Option B — Structural Header-Path Matching + Spec-Lock Fingerprint**

We adopt **Option B** as the sole loop-targeting mechanism:

1. **AST-normalized header matching (not text grep).**
   A sidecar `loop while <cond>` or `loop for <pat> in <iter>` is parsed into Core AST and normalized (alpha-preserving for source variable names, stripping comments, whitespace, and redundant parentheses while preserving exact operator tokens since `&&`/`||` and `and`/`or` have distinct precedence in Heyon). It matches a loop in the target function's resolved AST at the corresponding **loop-nesting level**:
   - Top-level `loop` blocks inside `contract` match top-level loops of the function (regardless of whether the loop sits inside an `if`/`elsif`/`else`/`case` branch, because control-flow branches do not obscure loop identity unless two sibling loops share the exact same normalized header).
   - Nested `loop` blocks inside a `loop` block match loops nested directly inside that outer loop's body.
2. **Scoped variable visibility.**
   Inside a `loop` block, `invariant` and `decreases` expressions resolve names in the **exact lexical scope at the target loop's header** in Typed HIR (so local `let` bindings and `set` accumulators like `remaining`, `candidate`, `flags`, `multiple` are directly in scope, read-only, with zero duplication). `old(expr)` inside a loop refers to the value at function entry; `loop_entry(expr)` refers to the value upon first entering that loop.
3. **Explicit disambiguation (`#k`) for identical sibling headers.**
   If a function has two sibling loops with identical normalized headers (for example, two `while i < n` passes in the same function), the binder refuses an unqualified `loop while i < n` with `[contract_loop_ambiguous]` and lists the exact source lines, requiring `loop while i < n #1` and `loop while i < n #2`. (Notice that in real stdlib code like `stdlib/Sorting.hey:77-93` `sorting_merge_values`, the three sibling loops have distinct headers — `while li < ln and ri < rn`, `while li < ln`, and `while ri < rn` — so zero `#k` suffixes are needed!)
4. **Exact mismatch & drift detection via Spec-Lock Fingerprint.**
   Every bound loop records a structural fingerprint in `specs/contracts.lock.json`:
   ```json
   "loops": [
     {
       "selector": "while candidate * candidate <= limit",
       "occurrence": 1,
       "ast_path": "fn:number_theory_sieve_scan/while[0]",
       "header_hash": "sha256:9f3c...",
       "body_writes": ["flags", "candidate"],
       "source_line": 16
     }
   ]
   ```
   When source code changes:
   - **Comments, blank lines, or unrelated lines outside the loop change:** `ast_path` and `header_hash` still match cleanly — zero false alarms!
   - **The loop header changes (e.g., `<= limit` edited to `< limit`):** The binder fails immediately before running any solver with:
     ```text
     error[contract_loop_drift]: sidecar loop selector no longer matches target function
       --> specs/contracts/number_theory_contracts.hey:42
        | loop while candidate * candidate <= limit
        | ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^ no matching loop in `number_theory_sieve_scan`
       note: previously locked at stdlib/NumberTheory.hey:16 (header_hash sha256:9f3c...)
       help: candidate loops currently in `number_theory_sieve_scan`:
             - stdlib/NumberTheory.hey:16: `while candidate * candidate < limit`
             - stdlib/NumberTheory.hey:19: `while multiple <= limit` (nested)
     ```
   - **An unannotated loop is added inside a verified function at L4:** L4 refuses to assume an empty invariant if the loop mutates variables referenced in `ensures`, reporting `[contract_loop_missing_invariant]` with the exact new loop header ready to paste into the sidecar.

This achieves **zero source edits**, **readable self-documenting sidecars**, and **fail-closed drift detection**.

---

## 5. Anti-Gaming: Spec-Lock Hash & Axiom Ledger

Formal verification workflows — especially agent-assisted ones — face two classic failure modes:
1. **Silent spec weakening:** Weakening `ensures`, tightening `requires` to `false`, or dropping a `law` to turn a red proof green.
2. **Unchecked `assume` smuggling:** Inserting `assume true_by_wishful_thinking` inside a proof to bypass an unsolved VC.

This proposal blocks both structurally via `specs/contracts.lock.json`.

### 5.1 Dual-Hash Spec Lock (`spec_hash` vs. `code_hash`)

`specs/contracts.lock.json` stores two independent SHA-256 hashes per contract target and law:

```json
{
  "lock_version": 1,
  "heyon_version": "0.1.14",
  "targets": {
    "stdlib/HeyIntRanges.hey::HeyIntRanges.binary": {
      "sidecar": "specs/contracts/hey_int_ranges_contracts.hey",
      "spec_hash": "sha256:4a81d9e0...",
      "code_hash": "sha256:c17b22f4...",
      "verified_level": "L4",
      "axioms": [],
      "loops": []
    }
  },
  "axioms_ledger": [
    {
      "id": "AX_JSON_001",
      "sidecar": "specs/contracts/json_canonical_contracts.hey",
      "target": "Json.encode_canonical",
      "predicate_hash": "sha256:7d12aa91...",
      "reason": "Delegated to runtime shortest-roundtrip DTOA (hey_format_double_shortest), verified by spec 1022 & L2 float property suite; IEEE-754 decimal formatting is outside L4 QF_LIA/AUFLIA fragment.",
      "owner": "heyon-runtime-team",
      "runtime": "check",
      "approved_in_commit": "pending"
    }
  ]
}
```

How CI enforces separation of spec diffs and code diffs:

| Change Scenario | `spec_hash` | `code_hash` | `heyon verify --locked` Behavior |
|---|---|---|---|
| **Code refactor / bugfix** (spec untouched) | Unchanged | Changed | **Allowed.** Re-verifies code against the locked spec; prints `code_hash` delta. Impossible to cheat by editing the spec! |
| **Spec change without lock update** | Changed | Any | **Fails closed** (`[contract_spec_lock_mismatch]`). Forces explicit `heyon verify --update-spec-lock` and classifies the diff (`strengthened`, `weakened`, `modified`) in the PR summary! |
| **Loop header or nesting drift** | Unchanged | Changed | **Fails closed** (`[contract_loop_drift]`) with candidate loop headers and line numbers. |
| **New or modified `assume` not in `axioms_ledger`** | Changed | Any | **Fails closed** (`[contract_unledgered_axiom]`). |

### 5.2 Axiom Ledger Discipline

1. **No bare `assume expr`.** Every `assume` must be a named block (`assume AX_ID ... end`) with mandatory `predicate:`, `reason:`, and `owner:` fields.
2. **Ledger cross-check.** Every `assume` block must match an entry in `specs/contracts.lock.json#axioms_ledger` by `id` and `predicate_hash`.
3. **Receipt tainting.** Any target whose proof depends directly or transitively on an `assume` reports `status: proved_with_axioms` with its exact transitive axiom set. Release gates can enforce `heyon verify --zero-axioms` on critical modules (like `HeyIntRanges`, `NumberTheory`, and pure JSON core).
4. **Runtime checking of assumptions.** Unless explicitly marked `runtime: uncheckable` (e.g., universally quantified FFI axioms), L1 still evaluates `assume` predicates at runtime so a false assumption fails loudly during L1/L2 testing!

---

## 6. Five Worked Examples Against Real Heyon Modules

Every module name, function signature, field name, and loop header below is taken verbatim from Heyon `v0.1.14` (`3071f91`). Zero source files are modified.

---

### Example 1: `HeyIntRanges` Interval Algebra & `i64` Soundness

- **Untouched source:** [stdlib/HeyIntRanges.hey](../../../stdlib/HeyIntRanges.hey) (and operator IDs from [stdlib/HeyHirTypes.hey](../../../stdlib/HeyHirTypes.hey#L357-L369))
- **Sidecar path:** `specs/contracts/hey_int_ranges_contracts.hey`
- **What it verifies:**
  - Exact record shape `IntRange` (`{empty, min, max}`) with zero source annotations.
  - Abstract-interpretation soundness ($\gamma$-preservation) for `join`, `intersect`, `intersect_strict`, `negate`, and `binary` (`OP_ADD`, `OP_SUBTRACT`, `OP_MULTIPLY`).
  - Captures two subtle real properties of `stdlib/HeyIntRanges.hey`:
    1. `intersect_strict` (lines 213–233) is exact (`in_range?(x, result) == (in_range?(x, left) and in_range?(x, right))`), whereas `intersect` (lines 191–211) clamps disjoint `lo > hi` to `{empty: false, min: lo, max: lo}` (sound over-approximation, not exact).
    2. `negate` (lines 235–250) widens `-(-9223372036854775808)` to exact arbitrary-precision `9223372036854775808`, so `fits_i64?` holds only when `r.min > -9223372036854775808`.

```heyon
# Sidecar: specs/contracts/hey_int_ranges_contracts.hey
# Target:  stdlib/HeyIntRanges.hey (100% untouched)

import 'stdlib:HeyIntRanges'
import 'stdlib:HeyHirTypes'

shape IntRange exact
  empty: Bool
  min: Int?
  max: Int?

  invariant empty implies (min == nil and max == nil)
  invariant (not empty and min != nil and max != nil) implies min <= max
end

ghost fn i64_min()
  return -9223372036854775808
end

ghost fn i64_max()
  return 9223372036854775807
end

ghost fn fits_i64_int?(x)
  return x >= i64_min() and x <= i64_max()
end

ghost fn in_range?(x, r)
  if r == nil or r.empty
    return false
  end
  if r.min != nil and x < r.min
    return false
  end
  if r.max != nil and x > r.max
    return false
  end
  return true
end

contract HeyIntRanges.make(lo, hi)
  pure
  given lo: Int?, hi: Int?
  requires (lo != nil and hi != nil) implies lo <= hi
  returns IntRange
  aborts_if false
  ensures not result.empty and result.min == lo and result.max == hi
end

contract HeyIntRanges.fits_i64?(r)
  pure
  given r: IntRange?
  returns Bool
  aborts_if false
  ensures result implies (r != nil and not r.empty and r.min != nil and r.max != nil)
  ensures result implies (forall x: Int where in_range?(x, r): fits_i64_int?(x))
end

contract HeyIntRanges.join(left, right)
  pure
  given left: IntRange?, right: IntRange?
  returns IntRange?
  aborts_if false
  ensures (left != nil and right != nil) implies result != nil
  ensures (left != nil and right != nil) implies
    (forall x: Int: (in_range?(x, left) or in_range?(x, right)) implies in_range?(x, result))
  ensures (HeyIntRanges.fits_i64?(left) and HeyIntRanges.fits_i64?(right)) implies
    HeyIntRanges.fits_i64?(result)
end

contract HeyIntRanges.intersect_strict(left, right)
  pure
  given left: IntRange?, right: IntRange?
  returns IntRange?
  aborts_if false
  ensures (left != nil and right != nil) implies
    (forall x: Int: in_range?(x, result) == (in_range?(x, left) and in_range?(x, right)))
end

contract HeyIntRanges.intersect(left, right)
  pure
  given left: IntRange?, right: IntRange?
  returns IntRange?
  aborts_if false
  # Over-approximation: clamps disjoint lo > hi to singleton [lo, lo] rather than empty()
  ensures (left != nil and right != nil) implies
    (forall x: Int: (in_range?(x, left) and in_range?(x, right)) implies in_range?(x, result))
end

contract HeyIntRanges.negate(r)
  pure
  given r: IntRange?
  returns IntRange?
  aborts_if false
  ensures r == nil implies result == nil
  ensures r != nil implies (forall x: Int: in_range?(x, r) implies in_range?(0 - x, result))
  ensures (HeyIntRanges.fits_i64?(r) and r.min > i64_min()) implies HeyIntRanges.fits_i64?(result)
end

contract HeyIntRanges.binary(op_id, left, right)
  pure
  given op_id: Int, left: IntRange?, right: IntRange?
  returns IntRange?
  aborts_if false
  ensures (left == nil or right == nil) implies result == nil
  ensures (left != nil and right != nil and op_id == HeyHirTypes.OP_ADD()) implies
    (forall x: Int, y: Int: (in_range?(x, left) and in_range?(y, right)) implies in_range?(x + y, result))
  ensures (left != nil and right != nil and op_id == HeyHirTypes.OP_SUBTRACT()) implies
    (forall x: Int, y: Int: (in_range?(x, left) and in_range?(y, right)) implies in_range?(x - y, result))
  ensures (left != nil and right != nil and op_id == HeyHirTypes.OP_MULTIPLY()) implies
    (forall x: Int, y: Int: (in_range?(x, left) and in_range?(y, right)) implies in_range?(x * y, result))
end

law interval_i64_unboxing_sound(engines: [L2, L4, L5], samples: 2000)
  forall a: IntRange, b: IntRange, x: Int, y: Int
    where in_range?(x, a) and in_range?(y, b)
  let sum_r = HeyIntRanges.binary(HeyHirTypes.OP_ADD(), a, b)
  let diff_r = HeyIntRanges.binary(HeyHirTypes.OP_SUBTRACT(), a, b)
  let prod_r = HeyIntRanges.binary(HeyHirTypes.OP_MULTIPLY(), a, b)
  assert HeyIntRanges.fits_i64?(sum_r) implies fits_i64_int?(x + y)
  assert HeyIntRanges.fits_i64?(diff_r) implies fits_i64_int?(x - y)
  assert HeyIntRanges.fits_i64?(prod_r) implies fits_i64_int?(x * y)
end
```

---

### Example 2: Canonical JSON Round-Trip (Specs 1022 & 1023 + Bounded Float Scope)

- **Untouched source:** [stdlib/Json.hey](../../../stdlib/Json.hey)
- **Grounded in:**
  - [specs/compiler/1022_json_shortest_roundtrip_floats_contract.hey](../../../specs/compiler/1022_json_shortest_roundtrip_floats_contract.hey) (`hey_format_double_shortest`, `-0.0` preservation, non-finite rejection)
  - [specs/compiler/1023_canonical_json_stringify_contract.hey](../../../specs/compiler/1023_canonical_json_stringify_contract.hey) (canonical scalar preservation + fail-closed non-finite rejection)
- **Sidecar path:** `specs/contracts/json_canonical_contracts.hey`
- **What it verifies:**
  - Cleanly separates the **exact L4/L5 decidable JSON fragment** (`PureJson`, excluding `Float`, `Bytes`, `Secret`, `Callable`, strings with NUL bytes, and nesting depth `> 256` per `stdlib/Json.hey:1062,1100,1170` and Decision §3b) from **IEEE-754 finite floats** (`FiniteFloat`), which are verified by L1/L2 shortest-roundtrip laws and documented via an explicit, ledgered axiom when bridging into L4.
  - Captures exact `aborts_if` boundaries for `Json.encode_canonical` and `Json.decode`.

```heyon
# Sidecar: specs/contracts/json_canonical_contracts.hey
# Target:  stdlib/Json.hey (100% untouched)
# Grounded in specs 1022 & 1023

import 'stdlib:Json'
import 'stdlib:Bytes'

# Decidable pure JSON value fragment (Decision §3b: excludes Float, Bytes, Secret, Callable)
shape JsonString = Str where Bytes.find_byte(Bytes.from_text(self, 'utf-8'), 0, 0) < 0

shape PureJson = Nil | Bool | Int | JsonString | Array<PureJson> | Map<JsonString, PureJson>

shape DecodeOutcome exact
  ok: Bool
  value: Any
  error: Str

  invariant ok implies error == ''
  invariant not ok implies (value == nil and len(error) > 0)
end

ghost fn json_max_list_depth(items, idx)
  if idx >= len(items)
    return 0
  end
  let head_d = json_depth(items[idx])
  let tail_d = json_max_list_depth(items, idx + 1)
  if head_d > tail_d
    return head_d
  end
  return tail_d
end

ghost fn json_depth(v)
  if type(v) == 'array'
    return 1 + json_max_list_depth(v, 0)
  elsif type(v) == 'object'
    return 1 + json_max_list_depth(values(v), 0)
  end
  return 0
end

ghost fn non_finite_float?(v)
  return type(v) == 'float' and (v != v or (v - v) != 0.0)
end

ghost fn has_unencodable?(v)
  let t = type(v)
  if t == 'nil' or t == 'boolean' or t == 'integer' or t == 'string' or t == 'bytes'
    return false
  elsif t == 'float'
    return non_finite_float?(v)
  elsif t == 'array'
    return exists i: Int where 0 <= i and i < len(v): has_unencodable?(v[i])
  elsif t == 'object'
    return exists k: Str in keys(v): has_unencodable?(v[k])
  end
  # secret, callable, actor, worker, or runtime handle (stdlib/Json.hey:570-578)
  return true
end

contract Json.encode(value)
  pure
  given value: Any
  # Fails closed on non-finite floats (spec 1023), secrets, callables, and runtime handles
  aborts_if has_unencodable?(value)
  returns Str
end

contract Json.decode_result(text)
  pure
  given text: Any
  returns DecodeOutcome
  aborts_if false
  ensures type(text) != 'string' implies (not result.ok and result.error == 'JSON text must be a string')
end

contract Json.decode(text)
  pure
  given text: Any
  aborts_if type(text) != 'string' or not Json.decode_result(text).ok
  ensures result == Json.decode_result(text).value
end

contract Json.encode_canonical(value)
  pure
  given value: PureJson
  requires json_depth(value) <= 256
  returns Str
  aborts_if false
  ensures Json.decode_result(result).ok
  ensures Json.decode_result(result).value == value

  assume AX_JSON_001
    predicate: forall f: FiniteFloat:
      Json.decode_result(Json.encode_canonical(f)).ok
        and Json.encode_canonical(Json.decode_result(Json.encode_canonical(f)).value) == Json.encode_canonical(f)
    reason: 'IEEE-754 shortest-roundtrip decimal formatting (hey_format_double_shortest, spec 1022) is verified by L2 seeded float property tests and regression_json_shortest_roundtrip_floats.sh; bit-exact DTOA is outside the L4 SMT fragment.'
    owner: 'heyon-runtime-team'
    runtime: check
    discharged_by: 'specs/compiler/1022_json_shortest_roundtrip_floats_contract.hey'
  end
end

# Exact round-trip over pure (float-free) JSON values — full L2 + L4 + L5 coverage
law canonical_json_pure_roundtrip(engines: [L2, L4, L5], samples: 5000, max_depth: 12)
  forall x: PureJson where json_depth(x) <= 256
  let encoded = Json.encode_canonical(x)
  let decoded = Json.decode_result(encoded)
  assert decoded.ok
  assert decoded.value == x
  assert Json.encode_canonical(decoded.value) == encoded
end

# Bounded IEEE-754 finite float shortest-roundtrip & -0.0 canonical text stability (L2 only per §3b)
law canonical_json_finite_float_roundtrip(engines: [L1, L2], samples: 10000)
  forall f: FiniteFloat
  let encoded = Json.encode_canonical(f)
  let decoded = Json.decode_result(encoded)
  assert decoded.ok
  assert type(decoded.value) == 'float'
  # Comparing canonical text preserves -0.0 vs 0.0 distinction (spec 1022)
  assert Json.encode_canonical(decoded.value) == encoded
end

# Key-order invariance: two objects with identical key-value pairs share one canonical encoding
law canonical_json_key_order_invariant(engines: [L2, L4, L5], samples: 2000)
  forall a: Map<JsonString, PureJson>, b: Map<JsonString, PureJson>
    where json_depth(a) <= 16 and len(keys(a)) == len(keys(b))
      and (forall k: JsonString in keys(a): has?(b, k) and a[k] == b[k])
  assert Json.encode_canonical(a) == Json.encode_canonical(b)
end
```

---

### Example 3: Package Resolver Determinism, Constraint Satisfaction & Termination

- **Untouched source:** [stdlib/Packages.hey](../../../stdlib/Packages.hey) (`Packages.semver`, `Packages.compare_versions`, `Packages.requirement_matches_v2?`, `Packages.resolve_best`, plus internal helpers `packages_sort_versions_range` at line 2180, `packages_graph_search_candidates` at line 2504, and `packages_graph_resolve_roots` at line 2573)
- **Sidecar path:** `specs/contracts/packages_resolver_contracts.hey`
- **What it verifies:**
  - **Constraint satisfaction & optimality** of `Packages.resolve_best(registry, dependency)` (lines 911–948): any `Result.ok(m)` returned is in `registry.packages`, matches `dependency.name` and `dependency.requirement`, and is `>=` every other matching candidate under `Packages.compare_versions`.
  - **Determinism** (`law resolve_best_deterministic`): independent of registry insertion order because `PackageRegistry` enforces unique `name@version` keys (`Packages.id(m)`).
  - **Termination (`decreases`)** on the real recursive/iterative resolver machinery in `stdlib/Packages.hey`, including catching the exact L3 bounds precondition `lo < hi` required by `packages_sort_versions_range` (line 2181–2182: `if hi - lo <= 1 return [vers[lo]] end`!).

```heyon
# Sidecar: specs/contracts/packages_resolver_contracts.hey
# Target:  stdlib/Packages.hey (100% untouched)

import 'stdlib:Packages'
import 'stdlib:Result'

shape Semver exact
  kind: 'semver'
  major: Int where major >= 0
  minor: Int where minor >= 0
  patch: Int where patch >= 0
  version: Str

  invariant version == '' + major + '.' + minor + '.' + patch
end

shape VersionRange exact
  kind: 'package_version_range'
  minimum: Semver
  maximum_exclusive: Semver

  invariant Packages.compare_versions(minimum, maximum_exclusive) <= 0
end

shape PackageRequirement
  kind: 'package_requirement'
  match: 'any' | 'exact' | 'at_least' | 'range'
  version?: Semver
  range?: VersionRange

  invariant (match == 'exact' or match == 'at_least') implies version != nil
  invariant match == 'range' implies range != nil
end

shape PackageManifest
  kind: 'package'
  name: Str where len(trim(name)) > 0
  version: Str where Packages.parse_semver(version).ok
  modules: Array<Str> where len(modules) > 0
  dependencies: Array<Object>
end

shape PackageDependency exact
  kind: 'dependency'
  name: Str where len(trim(name)) > 0
  requirement: Str | PackageRequirement
end

shape PackageRegistry exact
  kind: 'package_registry'
  packages: Map<Str, PackageManifest>

  invariant forall k: Str in keys(packages): k == Packages.id(packages[k])
end

ghost fn manifest_matches_dep?(manifest, dependency)
  if manifest.name != dependency.name
    return false
  end
  let parsed = Packages.parse_semver(manifest.version)
  if not parsed.ok
    return false
  end
  if type(dependency.requirement) == 'string'
    if starts_with?(dependency.requirement, '=')
      return manifest.version == trim(slice(dependency.requirement, 1, len(dependency.requirement) - 1))
    end
    return manifest.version == dependency.requirement
  end
  return Packages.requirement_matches_v2?(dependency.requirement, parsed.value)
end

contract Packages.compare_versions(left, right)
  pure
  given left: Semver, right: Semver
  returns Int
  aborts_if false
  ensures (result == 0) == (left.major == right.major and left.minor == right.minor and left.patch == right.patch)
  ensures Packages.compare_versions(right, left) == 0 - result
end

contract Packages.resolve_best(registry, dependency)
  pure
  given registry: PackageRegistry, dependency: PackageDependency
  aborts_if false

  # Constraint satisfaction & maximality when resolution succeeds
  ensures result.ok implies (
    exists k: Str in keys(registry.packages): registry.packages[k] == result.value
  )
  ensures result.ok implies manifest_matches_dep?(result.value, dependency)
  ensures result.ok implies (
    forall k: Str in keys(registry.packages) where manifest_matches_dep?(registry.packages[k], dependency):
      Packages.compare_versions(
        Packages.parse_semver(result.value.version).value,
        Packages.parse_semver(registry.packages[k].version).value
      ) >= 0
  )

  # Completeness: error only when zero matching candidates exist
  ensures (not result.ok) implies (
    result.code == 'package_missing' and
    (forall k: Str in keys(registry.packages): not manifest_matches_dep?(registry.packages[k], dependency))
  )

  loop for manifest in values(registry.packages)
    invariant best == nil implies best_version == nil
    invariant best != nil implies (
      manifest_matches_dep?(best, dependency)
      and Packages.parse_semver(best.version).ok
      and best_version == Packages.parse_semver(best.version).value
    )
  end
end

# Determinism: same manifest set in any key/insertion order resolves identically
law resolve_best_deterministic(engines: [L2, L4, L5], samples: 2000)
  forall reg_a: PackageRegistry, reg_b: PackageRegistry, dep: PackageDependency
    where len(keys(reg_a.packages)) == len(keys(reg_b.packages))
      and (forall k: Str in keys(reg_a.packages): has?(reg_b.packages, k) and reg_a.packages[k] == reg_b.packages[k])
  let ra = Packages.resolve_best(reg_a, dep)
  let rb = Packages.resolve_best(reg_b, dep)
  assert ra.ok == rb.ok
  assert ra.ok implies ra.value == rb.value
end

# --- Internal resolver termination & bounds proofs (stdlib/Packages.hey) ---

internal contract packages_sort_versions_range(vers, lo, hi)
  pure
  given vers: Array<Str>, lo: Int, hi: Int
  # Essential L3 precondition: line 2182 indexes vers[lo] when hi - lo <= 1
  requires 0 <= lo and lo < hi and hi <= len(vers)
  returns Array<Str>
  aborts_if false
  decreases hi - lo
  ensures len(result) == hi - lo
end

internal contract packages_graph_search_candidates(graph, dependency, parent, direct, items, candidate_start, registry_source, shown_req)
  given items: Array<Object>, candidate_start: Int
  requires 0 <= candidate_start and candidate_start <= len(items)
  ensures result.ok implies (candidate_start <= result.selected_index and result.selected_index < len(items))
  ensures (not result.ok) implies result.selected_index == -1

  loop while i < count
    invariant candidate_start <= i and i <= count and count == len(items)
    decreases count - i
  end
end

ghost fn max_candidates(graph, dep_name)
  let parsed = packages_project_dependency_parse(dep_name, graph.root_dependencies[dep_name])
  if not parsed.ok
    return 0
  end
  let dep = parsed.value
  if dep.registry_source != nil
    let cands = packages_registry_candidates(graph.project, dep.registry_source, nil, dep.name, dep.requirement)
    if not cands.ok
      return 0
    end
    return len(cands.items)
  end
  let cands = packages_registry_candidates(graph.project, graph.default_registry_source, graph.default_registry_sha256, dep.name, dep.requirement)
  if not cands.ok
    return 0
  end
  return len(cands.items)
end

internal contract packages_graph_resolve_roots(graph, root_keys, index)
  given root_keys: Array<Str>, index: Int
  requires 0 <= index and index <= len(root_keys)
  decreases len(root_keys) - index

  loop while searching
    invariant candidate_start >= 0
    # Backtracking terminates because each failed backtrackable root attempt strictly increases
    # candidate_start up to the finite number of registry candidates for root_keys[index].
    assume AX_PKG_001
      predicate: candidate_start <= max_candidates(graph, root_keys[index])
      reason: 'Registry snapshot is immutable during one resolve_roots call; packages_graph_resolve_dependency_from returns ok:false once candidate_start >= len(items).'
      owner: 'heyon-packages-team'
      runtime: check
    end
    decreases max_candidates(graph, root_keys[index]) - candidate_start
  end
end
```

---

### Example 4: Record Shapes & Invariants (`stdlib/Schema.hey` + Domain Record `Account`)

- **Untouched sources:**
  - [stdlib/Schema.hey](../../../stdlib/Schema.hey) (`Schema.object`, `Schema.errors`, `Schema.valid?`, `Schema.validate`)
  - [stdlib/Result.hey](../../../stdlib/Result.hey) (`Result.ok`, `Result.error_value`)
  - Application module `src/account_ledger.hey` (standard untyped Heyon module using `Schema` at its JSON boundary)
- **Sidecar path:** `specs/account_ledger_contracts.hey`
- **What it verifies:**
  - Shows how sidecar `shape` blocks specify **both** stdlib structural records (`SchemaDescriptor`, `SchemaError`, `ResultRecord`) AND domain records (`Account`) with cross-field business invariants, with zero annotations in source.
  - Bridges `Schema.validate` (runtime JSON ingress) to deductive `contract` + `law` conservation invariants (`AccountLedger.transfer`).

```heyon
# Sidecar: specs/account_ledger_contracts.hey
# Targets: stdlib/Schema.hey, stdlib/Result.hey, and ../src/account_ledger.hey (all untouched)

import 'stdlib:Schema'
import 'stdlib:Result'
import '../src/account_ledger.hey'

# --- Stdlib Schema & Result record shapes ---

shape SchemaDescriptor
  kind: 'schema'
  type: 'any' | 'string' | 'integer' | 'number' | 'boolean' | 'nil'
      | 'literal' | 'enum' | 'array' | 'map' | 'object' | 'one_of'
end

shape SchemaError exact
  kind: 'schema_error'
  path: Str where starts_with?(path, '$')
  code: Str where len(code) > 0
  expected: Str
  actual: Str
  message: Str where len(message) > 0
end

shape ResultRecord<T, E> exact
  kind: 'result'
  ok: Bool
  value: T | E
  error: Str
  code: Str

  invariant ok implies (code == 'ok' and error == '')
  invariant not ok implies len(error) > 0
end

contract Schema.errors(value, descriptor)
  pure
  given value: Any, descriptor: SchemaDescriptor
  returns Array<SchemaError>
  aborts_if false
end

contract Schema.valid?(value, descriptor)
  pure
  given value: Any, descriptor: SchemaDescriptor
  returns Bool
  aborts_if false
  ensures result == (len(Schema.errors(value, descriptor)) == 0)
end

contract Schema.validate(value, descriptor)
  pure
  given value: Any, descriptor: SchemaDescriptor
  returns ResultRecord<Any, Array<SchemaError>>
  aborts_if false
  ensures result.ok == Schema.valid?(value, descriptor)
  ensures result.ok implies result.value == value
  ensures (not result.ok) implies (
    result.code == 'schema_invalid'
    and result.value == Schema.errors(value, descriptor)
    and len(result.value) > 0
  )
end

# --- Domain record shape with cross-field invariants ---

shape Account exact
  id: Str where len(id) > 0
  currency: 'USD' | 'EUR' | 'GBP'
  balance_cents: Int
  limit_cents: Int where limit_cents >= 0
  status: 'active' | 'frozen'

  # Overdraft invariant: active accounts cannot breach credit limit; frozen accounts cannot be negative
  invariant balance_cents >= 0 - limit_cents
  invariant status == 'frozen' implies balance_cents >= 0
end

shape TransferPair exact
  from: Account
  to: Account
end

contract AccountLedger.parse_account(raw_json_value)
  pure
  given raw_json_value: Any
  returns ResultRecord<Account, Array<SchemaError>>
  aborts_if false
  ensures result.ok implies Schema.valid?(raw_json_value, AccountLedger.account_schema())
  ensures result.ok implies (result.value is Account)
end

contract AccountLedger.transfer(from_acct, to_acct, amount_cents)
  pure
  given from_acct: Account, to_acct: Account, amount_cents: Int
  requires amount_cents > 0
  requires from_acct.id != to_acct.id
  returns ResultRecord<TransferPair, Str>
  aborts_if false

  # Domain guards: currency match, active status, sufficient funds within overdraft limit
  ensures (from_acct.currency != to_acct.currency) implies (not result.ok and result.code == 'currency_mismatch')
  ensures (from_acct.status != 'active' or to_acct.status != 'active') implies (not result.ok and result.code == 'account_frozen')
  ensures (from_acct.balance_cents - amount_cents < 0 - from_acct.limit_cents) implies
    (not result.ok and result.code == 'insufficient_funds')

  # Conservation of money and identity preservation on success
  ensures result.ok implies (
    result.value.from.id == from_acct.id
    and result.value.to.id == to_acct.id
    and result.value.from.balance_cents == from_acct.balance_cents - amount_cents
    and result.value.to.balance_cents == to_acct.balance_cents + amount_cents
  )
end

law transfer_conserves_total_balance(engines: [L2, L4, L5], samples: 5000)
  forall a: Account, b: Account, amt: Int
    where amt > 0 and a.id != b.id
  let res = AccountLedger.transfer(a, b, amt)
  assert res.ok implies (
    (res.value.from.balance_cents + res.value.to.balance_cents) == (a.balance_cents + b.balance_cents)
    and (res.value.from is Account)
    and (res.value.to is Account)
  )
end
```

---

### Example 5: Loop-Bearing Stdlib Functions (`stdlib/NumberTheory.hey`)

- **Untouched source:** [stdlib/NumberTheory.hey](../../../stdlib/NumberTheory.hey)
  - Public single-loop function: `NumberTheory.fibonacci(index)` (lines 71–85, `while remaining > 0`)
  - Private single-loop helper: `number_theory_gcd_positive(left, right)` (lines 49–58, `while b != 0`)
  - Private **nested-loop** helper: `number_theory_sieve_scan(initial_flags, limit)` (lines 13–27, outer `while candidate * candidate <= limit` containing inner `while multiple <= limit`)
- **Sidecar path:** `specs/contracts/number_theory_contracts.hey`
- **What it verifies:**
  - Demonstrates **Option B structural loop targeting** on both a single-loop public function and a nested two-loop private helper with **zero source edits**.
  - Simultaneously feeds **L3 no-abort proofs** (`flags[candidate]` at line 17 and `put(flags, multiple, false)` at line 20 are proven strictly within `0 <= idx < len(flags)`, and `a % b` at line 53 is proven `b != 0`!) and **L4/L5 functional correctness & termination proofs**.

```heyon
# Sidecar: specs/contracts/number_theory_contracts.hey
# Target:  stdlib/NumberTheory.hey (100% untouched)

import 'stdlib:NumberTheory'

ghost fn fib_spec(n)
  if n <= 0
    return 0
  elsif n == 1
    return 1
  end
  return fib_spec(n - 1) + fib_spec(n - 2)
end

ghost fn prime_spec?(n)
  return n >= 2 and (forall d: Int where 2 <= d and d * d <= n: n % d != 0)
end

ghost fn divides?(d, n)
  return d > 0 and n % d == 0
end

# 1. Public single-loop function (stdlib/NumberTheory.hey:71-85)
contract NumberTheory.fibonacci(index)
  pure
  given index: Int
  returns Int?
  aborts_if false

  ensures index < 0 implies result == nil
  ensures index >= 0 implies result == fib_spec(index)

  loop while remaining > 0
    invariant 0 <= remaining and remaining <= index
    invariant current == fib_spec(index - remaining)
    invariant next == fib_spec(index - remaining + 1)
    decreases remaining
  end
end

# 2. Private Euclidean GCD loop (stdlib/NumberTheory.hey:49-58)
internal contract number_theory_gcd_positive(left, right)
  pure
  given left: Int, right: Int
  requires left >= 0 and right >= 0
  returns Int
  aborts_if false

  ensures result >= 0
  ensures (left == 0 and right == 0) implies result == 0
  ensures (left > 0 or right > 0) implies (
    result > 0
    and divides?(result, left)
    and divides?(result, right)
    and (forall d: Int where divides?(d, left) and divides?(d, right): d <= result)
  )

  loop while b != 0
    # Guard b != 0 + invariant b >= 0 discharges L3 no-abort for `a % b` at line 53
    invariant a >= 0 and b >= 0
    invariant forall d: Int where d > 0: (divides?(d, a) and divides?(d, b)) == (divides?(d, left) and divides?(d, right))
    decreases b
  end
end

# 3. Private nested-loop Sieve of Eratosthenes scan (stdlib/NumberTheory.hey:13-27)
internal contract number_theory_sieve_scan(initial_flags, limit)
  pure
  given initial_flags: Array<Bool>, limit: Int
  requires limit >= 2
  requires len(initial_flags) == limit + 1
  requires not initial_flags[0] and not initial_flags[1]
  requires forall k: Int where 2 <= k and k <= limit: initial_flags[k] == true
  returns Array<Bool>
  # L3 proof: flags[candidate] (line 17) and put(flags, multiple, false) (line 20) never OOB-abort
  aborts_if false

  ensures len(result) == limit + 1
  ensures not result[0] and not result[1]
  ensures forall p: Int where 2 <= p and p <= limit: result[p] == prime_spec?(p)

  loop while candidate * candidate <= limit
    invariant 2 <= candidate and candidate <= limit + 1
    invariant len(flags) == limit + 1
    invariant not flags[0] and not flags[1]
    invariant forall k: Int where 2 <= k and k <= limit:
      flags[k] == (not exists d: Int where 2 <= d and d < candidate: k % d == 0 and k != d)
    decreases (limit + 1) - candidate

    loop while multiple <= limit
      invariant candidate * candidate <= multiple
      invariant multiple % candidate == 0
      invariant len(flags) == limit + 1
      invariant not flags[0] and not flags[1]
      invariant forall m: Int where candidate * candidate <= m and m < multiple and m % candidate == 0:
        flags[m] == false
      invariant forall k: Int where 2 <= k and k <= limit and (k < candidate * candidate or k % candidate != 0):
        flags[k] == loop_entry(flags)[k]
      decreases (limit + candidate) - multiple
    end
  end
end

# Public sieve surface backed by the internal loop proofs above
contract NumberTheory.sieve(limit)
  pure
  given limit: Int
  returns Array<Int>
  aborts_if false
  ensures limit < 2 implies len(result) == 0
  ensures limit >= 2 implies (
    forall i: Int where 0 <= i and i < len(result):
      2 <= result[i] and result[i] <= limit and prime_spec?(result[i])
  )
  ensures forall i: Int where 0 <= i and i + 1 < len(result): result[i] < result[i + 1]
  ensures forall p: Int where 2 <= p and p <= limit and prime_spec?(p):
    exists i: Int where 0 <= i and i < len(result): result[i] == p
end

law gcd_divides_and_lcm_identity(engines: [L2, L4, L5], samples: 5000)
  forall a: Int, b: Int where a > 0 and b > 0
  let g = NumberTheory.gcd(a, b)
  let l = NumberTheory.lcm(a, b)
  assert g > 0
  assert a % g == 0 and b % g == 0
  assert g * l == a * b
end
```

---

## 7. CLI & Workflow Sketch (Non-Binding Preview)

To keep ergonomics aligned with existing `./bin/heyon test` and `./bin/heyon build`:

```sh
# L1 + L2: runtime blame checks + seeded property tests
./bin/heyon verify --level=2 --seed=42 specs/contracts/hey_int_ranges_contracts.hey

# L3: MIR no-abort proofs (integrates with HeyMirFacts + HeyMirVerify)
./bin/heyon verify --level=3 --locked specs/contracts/number_theory_contracts.hey

# L4: SMT deductive verification with strict zero-axiom release gate
./bin/heyon verify --level=4 --locked --zero-axioms specs/contracts/hey_int_ranges_contracts.hey

# Explicit human-reviewed spec lock refresh after intentional spec edits
./bin/heyon verify --update-spec-lock specs/contracts/json_canonical_contracts.hey
```

All intermediate verification artifacts (generated SMT-LIB2 scripts, solver traces, Lean 4 modules, instrumented L1 binaries) are written exclusively to `build/verify/`, keeping `src/` and `stdlib/` 100% clean per Spec 1037.

---

## 8. Open Questions for Phase 1 Implementation

1. **Mutually recursive `ghost fn` termination:** Should Phase 1 require explicit `decreases` on recursive `ghost fn`s (like `fib_spec`), or allow structurally-decreasing auto-detection for single-argument `Int` recursion?
2. **`self` binding in `shape` field `where` clauses:** Example 2 uses `self` inside a scalar alias `shape JsonString = Str where ...`; confirm whether `self` should be a sidecar-only contextual identifier or whether users should write a named binder (`shape JsonString(s) = Str where ...`).
3. **Cross-module `internal contract` testing for stdlib:** Confirm package-boundary rules so `specs/contracts/*_contracts.hey` in the `heyon` repo can bind `internal contract` to `stdlib/*.hey` private helpers while third-party packages can only write `internal contract` against their own `src/*.hey` files.
