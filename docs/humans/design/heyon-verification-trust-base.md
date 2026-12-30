# Heyon Verification Trust-Base (TCB)

- **Status:** Design baseline (Phase 0, Step 6 — Formal Verification Runbook)
- **Measured Repository Baseline:** `/Users/jthomas/dev/heyon` at commit `3071f91` (`3071f91283096e67820b0e598c7eab2bc4f7e0bb`, tag `v0.1.14`, `v0.1.14-5-g3071f91`)
- **Runtime ABI Identity (`HEY_STDLIB_ARCHIVE_ABI_ID`):** `f3c1f27f2fa544614041aadaeeb91a3bbb47f984dc5c9f8936678ce856408c65`
- **Owner:** Heyon Compiler & Verification Maintainers (`GippiPiTy` / Compiler Team)

---

## 1. Purpose and Core Rule

A formal verification claim (`proved`) is never absolute: it is a conditional theorem of the form **"if every component in the Trusted Computing Base (TCB) obeys its specification, then the stated property holds of the compiled program."**

This document enumerates **every** software, toolchain, cryptographic, specification, and human-process component that can make a Heyon `proved` claim false. It obeys three non-negotiable rules:

1. **Zero silent trust:** Every component inside the TCB is listed with measured repository paths and line counts (LOC) at commit `3071f91`, its exact soundness failure mode, the assurance levels it affects, its explicit owner, and either a concrete mitigation roadmap or an explicit **`accepted`** risk designation with rationale.
2. **Separate search from checking:** Whenever possible, complex heuristics, analyzers, and solvers live *outside* the TCB and emit checkable artifacts validated by a smaller independent checker (already started with `HeyMirVerify.hey`, extended in Phases 3–5 to proof certificates and Lean 4).
3. **Every proof receipt discloses its assumptions:** No tool or build step may emit an unqualified `proved` verdict while relying on unchecked `assume` statements, unverified `extern` contracts, native FFI extensions, or unverified bootstrap builds.

---

## 2. Assurance Levels (`L1`–`L5`) and TCB Trajectory

Heyon's verification architecture stratifies claims into five cumulative assurance levels:

| Level | Name | What Is Claimed | Key TCB Shift |
| --- | --- | --- | --- |
| **`L1`** | **Checked (Dynamic & Structural)** | Spec/property tests, ASan/TSan/UBSan gates, runtime assertions, and `HeyMirVerify` MIR well-formedness hold on tested inputs. | Execution runtime + test oracle + `HeyMirVerify`. |
| **`L2`** | **Compiler-Verified Static Invariants** | Static type/effect soundness, `HeyIntRanges` exact `[lo..hi]` `i64` interval bounds, SSA dominance, Perceus borrow/credit/region safety, and `L-ACT-37` non-blocking actor/web invariants hold for all inputs. | `HeyMirFacts` & `HeyMirOwnership` are **untrusted producers**; `HeyMirVerify` (+ shared `HeyIntRanges`) is the **trusted checker**. |
| **`L3`** | **SMT-Backed Automated Proofs (Phase 3)** | User- and stdlib-authored contracts (`requires`/`ensures`/invariants) are translated by a VC generator and discharged by an external SMT solver (Z3 / cvc5). | **VC generator AND SMT solver (Z3/cvc5) are inside the TCB** during Phase 3. |
| **`L4`** | **Independently Checked Certificates (Phase 5)** | SMT solvers act solely as untrusted search oracles emitting proof certificates (e.g., Alethe/LFSC-class objects) checked by a small standalone **Heyon Certificate Checker**. | **Z3/cvc5 exit the TCB**; the compact Heyon Certificate Checker enters the TCB. |
| **`L5`** | **Foundational Machine-Checked Proofs (Lean 4)** | Critical algorithms, compiler passes (e.g., `HeyIntRanges` algebra, core MIR semantics, certificate checker soundness), or high-assurance specifications are proved in **Lean 4** and bound to Heyon artifacts via hashed spec-locks. | Proof search & tactics are **untrusted**; only the **Lean 4 kernel** (cross-checked by external Lean checkers) + Heyon-to-Lean spec/extraction bridge remain in the TCB. |

---

## 3. Architecture: Untrusted Search/Optimization vs. Trusted Checking/Execution

The diagram below separates **untrusted** search, synthesis, and optimization machinery (left/top) from the **trusted** checking, lowering, runtime, and attestation boundary (right/bottom).

```mermaid
flowchart TB
  subgraph UNTRUSTED["Untrusted Search, Synthesis and Optimization (Bugs cause rejection or suboptimal code, not false 'proved')"]
    U_AI["AI / Human Proof and Invariant Synthesizer"]
    U_FACTS["MIR Fact Discovery (stdlib/HeyMirFacts.hey: 4,187 LOC)"]
    U_OWN["Ownership, Perceus and Region Planner (stdlib/HeyMirOwnership.hey: 5,205 LOC)"]
    U_OPT["MIR Physical / ABI / Liveness Heuristics (HeyMirPhysical, HeyMirLiveness, HeyMirResultAbi)"]
    U_SMT["SMT Solvers: Z3 / cvc5 (UNTRUSTED in Phase 5 / L4; TRUSTED in Phase 3 / L3)"]
    U_LEAN_ELAB["Lean 4 Elaborator and Tactics (L5 search only)"]
  end

  subgraph TRUSTED_CHECK["Trusted Specification and Verification Gate (Bugs here can make 'proved' false)"]
    T_SPEC["Human Spec Review + Spec-Lock Hasher + Vacuity Checker"]
    T_FRONT["Frontend: Lexer, Parser, Resolver, Overridable Ops, HIR Typing (28 .hey files, 38,249 LOC)"]
    T_LOWER["HIR-to-MIR Semantic Lowering (HeyMirLowering.hey + HeyMirSsa.hey + HeyIr.hey)"]
    T_RANGES["Shared Interval Algebra (stdlib/HeyIntRanges.hey: 307 LOC) -- SHARED SINGLE POINT OF FAILURE"]
    T_VERIFY["Independent MIR Verifier (stdlib/HeyMirVerify.hey: 6,633 LOC)"]
    T_VCG["Planned VC Generator (Phase 2-3)"]
    T_CERT["Planned Heyon Certificate Checker (Phase 5 / L4)"]
    T_LEAN_K["Lean 4 Kernel + External Checker (L5)"]
    T_RECEIPT["Receipt, Assumption Ledger and PQ Signature Verifier (tools/hey_pq_sign.hey: 1,006 LOC)"]
  end

  subgraph TRUSTED_EXEC["Trusted Code Generation, Bootstrap and Execution Base (Bugs break semantic preservation at runtime)"]
    E_LLVM_EMIT["MIR-to-LLVM Emitter (stdlib/HeyMirLlvm.hey: 11,888 LOC) + Driver"]
    E_LLVM["Upstream LLVM Toolchain (opt, ThinLTO, llc, lld, clang)"]
    E_RUNTIME["C OS PAL and Runtime (runtime/: 75 C/H/INC files, 74,791 LOC)"]
    E_BOOT["C Bootstrap Driver + Seed (bootstrap.c: 1,089 LOC; seed/: ~87.6 MiB C) -- Trusting Trust"]
    E_FFI["Native FFI Bridge (pal_ffi.c: 1,527 LOC) + External C / OpenSSL / GPU Drivers"]
    E_HW["OS Kernel, Syscalls and CPU Hardware (Accepted Risk)"]
  end

  U_AI -->|"candidate code, specs, invariants"| T_SPEC
  T_SPEC -->|"locked source + spec"| T_FRONT
  T_FRONT --> T_LOWER
  T_LOWER --> U_FACTS
  U_FACTS --> U_OPT
  U_OPT --> U_OWN
  U_FACTS -.->|"shares algebra"| T_RANGES
  U_OWN -->|"annotated MIR"| T_VERIFY
  T_RANGES --> T_VERIFY

  T_VERIFY -->|"verified MIR"| T_VCG
  T_VCG -->|"SMT queries"| U_SMT
  U_SMT -->|"Phase 5 proof certificates"| T_CERT
  U_SMT -.->|"Phase 3 direct UNSAT (trusted until Phase 5)"| T_RECEIPT
  T_CERT -->|"checked L4 verdict"| T_RECEIPT
  U_LEAN_ELAB -->|"proof term"| T_LEAN_K
  T_LEAN_K -->|"checked L5 theorem"| T_RECEIPT
  T_VERIFY -->|"L2 MIR verdict"| T_RECEIPT

  T_VERIFY -->|"verified MIR"| E_LLVM_EMIT
  E_LLVM_EMIT --> E_LLVM
  E_LLVM --> E_RUNTIME
  E_BOOT -.->|"builds self-hosted compiler binaries"| T_FRONT
  E_BOOT -.->|"builds self-hosted compiler binaries"| E_LLVM_EMIT
  E_RUNTIME --> E_FFI
  E_RUNTIME --> E_HW
  E_FFI --> E_HW
```

---

## 4. Measured Codebase Footprint (`3071f91`, `v0.1.14`)

All file counts and line counts (`wc -l`) were measured directly from `/Users/jthomas/dev/heyon` at commit `3071f91`.

| Subsystem | Repo Location | Files | Measured LOC | Current TCB Status |
| --- | --- | ---: | ---: | --- |
| Generated syntax & operator tables | `compiler/generated/**/*.hey` | 4 | 3,391 | **Trusted** (defines grammar/operator semantics) |
| Frontend: Lexer, parser, HEYX, syntax | `stdlib/Hey{Tokens,SyntaxTree,XFrontend,...}.hey` | 11 | 9,082 | **Trusted** |
| Frontend: Resolver, overridable ops, cache | `stdlib/Hey{Names,ProgramResolution,ModuleCache,...}.hey` | 6 | 13,530 | **Trusted** |
| Frontend: HIR builder & monotone typing | `stdlib/HeyHir*.hey` | 7 | 12,246 | **Trusted** |
| Middle-end: MIR lowering, SSA, physical & ABI | `stdlib/Hey{Ir,Mir,MirLowering,MirSsa,MirPhysical,...}.hey` | 12 | 14,347 | **Split** (semantic lowering trusted; physical/ABI hints re-checked) |
| Analysis producers (`HeyMirFacts`, `HeyMirOwnership`) | `stdlib/HeyMirFacts.hey`, `stdlib/HeyMirOwnership.hey` | 2 | 9,392 | **Untrusted** for invariants re-checked by `HeyMirVerify` |
| Shared interval algebra (`HeyIntRanges`) | `stdlib/HeyIntRanges.hey` | 1 | 307 | **Trusted (high-risk shared dependency)** |
| Independent MIR Verifier (`HeyMirVerify`) | `stdlib/HeyMirVerify.hey` | 1 | 6,633 | **Trusted** (primary L2 checker) |
| Compiler-owned pure prelude algorithms | `stdlib/HeyCollectionAlgos.hey`, `stdlib/HeyPureAlgos.hey` | 2 | 538 | **Trusted** when invoked by verified code |
| Backends (`HeyMirLlvm`, `HeyMirC`, `HeyGpuCodegen`, `HeyMirTier0`) | `stdlib/Hey{MirLlvm,MirC,GpuCodegen,MirTier0}.hey` | 4 | 17,736 | **Trusted** (`HeyMirLlvm` 11,888 LOC is production backend) |
| Runtime `extern fn` bindings | `stdlib/runtime_bindings/HeyPrelude.hey` | 1 | 802 | **Trusted** (declares C PAL ABI & range/effect contracts) |
| Compiler driver, pipeline, bootstrap & native gen tools | `tools/hey_{driver,selfc,bootstrap,native,abi,codegen}*.hey` | 15 | 10,968 | **Trusted** (wiring, opt flags, ABI hashing, fixpoint) |
| Post-quantum release/receipt signing | `tools/hey_pq_sign.hey` | 1 | 1,006 | **Trusted** (ML-DSA-65 / SLH-DSA attestation) |
| C OS PAL & Runtime (`*.c`, `*.h`, `*.inc`) | `runtime/` | 75 | 74,791 | **Trusted** (43 `.c` = 55,594; 24 `.h` = 9,608; 8 `.inc` = 9,589) |
| Cold-start C11 Bootstrap Driver | `bootstrap.c` (+ 3 `runtime/` boot headers counted above) | 1 | 1,089 | **Trusted** (bootstrap root; +2,547 LOC in boot headers) |
| Committed C Bootstrap Seed (`seed/`) | `seed/hey_{selfc_pipeline,resolve}.c.tar.xz` + metadata | 5 | ~87.6 MiB C | **Trusted (Trusting Trust)** — 91,867,027 B uncompressed C |

*(Note: All 46 `stdlib/Hey*.hey` compiler-owned files sum to exactly 83,811 LOC out of 166 total `stdlib/**/*.hey` files totaling 130,036 LOC.)*

---

## 5. Verification Trust-Base (TCB) Matrix

Every row below identifies a concrete TCB component, how a defect could falsify a `proved` verdict, which assurance levels (`L1`–`L5`) are exposed, the explicit owner, and either concrete existing + planned mitigations or an explicit **`accepted`** risk designation.

### 5.1 Compiler Frontend (Source-to-HIR)

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **Generated Syntax & Operator Tables** — `compiler/generated/final_syntax/HeyFinalSyntaxNodes.hey` (2,211), `HeyFinalSyntaxNames.hey` (814), `HeyFinalSyntaxOperators.hey` (227), `compiler/generated/HeyOperatorTokens.hey` (139); 4 `.hey` files, **3,391 LOC** (+ `module_closure_manifest.json`, 341 lines) | Incorrect operator precedence, associativity, `read_overridable` flag, or node slot layout causes a specification or program expression (e.g., `a + b * c`, logical `and`/`or`/`!`) to parse to a different AST than human readers and reviewers intend. | `L1`–`L5` | `GippiPiTy` / Compiler Frontend Team | **Existing:** Single-source schema generation with drift-check gates (`docs/humans/compiler-pipeline.md`), closed operator registry (no ad-hoc parser precedence). **Phase 1–2:** Pin operator table hash in spec-lock; add canonical pretty-printer round-trip check (`parse(pretty(ast)) == ast`) on verified modules and specs. |
| **Lexer, Parser, HEYX & Lossless Syntax** — `stdlib/HeySyntaxTree.hey` (4,829), `HeyTokens.hey` (1,442), `HeyXFrontend.hey` (1,096), `HeyEheyTemplate.hey` (882), `HeyDiagnostics.hey` (300), `HeyLiteralData.hey` (171), `HeySource.hey` (89), `HeySyntaxBuffer.hey` (83), `HeySymbolInterner.hey` (75), `HeyTokenBuffer.hey` (67), `HeyExpressions.hey` (48); 11 files, **9,082 LOC** | Silently dropping a contract clause, mis-lexing integer/string/negative literals, mis-attaching `else`/`elsif` or block boundaries, or mangling `.heyx` spans causes the verifier to check a weaker AST than the source file on disk. | `L1`–`L5` | `GippiPiTy` / Compiler Frontend Team | **Existing:** Lossless byte spans; forbidden duplication invariant (tokenizer never disambiguates unary/infix `-`; parser never invents precedence); extensive `specs/language/` and `specs/compiler/` suites. **Phase 1–2:** Emit normalized AST/spec digest into receipts so humans can diff parsed contracts; differential fuzzing of lexer/parser on contract syntax. |
| **Name Resolver, Overridable-Operator Resolution & Module Cache** — `stdlib/HeyNames.hey` (5,970), `HeyProgramResolution.hey` (4,592), `HeyModuleCache.hey` (1,378), `HeyResolutionAttachment.hey` (1,359), `HeyWorkerConstructors.hey` (134), `HeySelectorNormalize.hey` (97); 6 files, **13,530 LOC** | Shadowing or stale `.heymod` cache binds an identifier or **overridable infix operator** (`HeyFinalSyntaxOperators.read_overridable` in `HeyNames.hey:2221`) to a different function at runtime than the one referenced in the proved specification; or ambiguous import claims resolve silently instead of diagnosing. | `L1`–`L5` | `GippiPiTy` / Compiler Frontend Team | **Existing:** Numeric `(unit_id, node_id)` lexical identities; `DIAG_AMBIGUOUS_IMPORT_BINDING` for colliding overridable operators; `test/gate_module_cache_invalidation.sh` and `test/gate_resolver_binary_cache_identity.rb`. **Phase 1–3:** Disallow unannotated overridable-operator hijacking inside `spec`/contract expressions; hash resolved `(unit_id, node_id)` call targets into spec-lock; bypass `.heymod` cache or verify content hash in `--verify` mode. |
| **HIR Builder & Monotone Type Inference** — `stdlib/HeyHirInference.hey` (3,911), `HeyHir.hey` (2,368), `HeyHirExpressions.hey` (1,764), `HeyHirStatements.hey` (1,526), `HeyHirModules.hey` (1,523), `HeyHirTypes.hey` (665), `HeyHirGraph.hey` (489); 7 files, **12,246 LOC** | Unsound type narrowing, wrong Layer-1 call-instance specialization (`@t<u>.<fn>#<Types>`), lost `Result<T>` error-path propagation, or mishandled short-circuit/destructuring semantics causes HIR typing to assert a narrower domain (e.g., `i64` instead of `BigInt`/dynamic) than runtime values can inhabit. | `L1`–`L5` | `GippiPiTy` / Compiler Frontend Team | **Existing:** Monotone worklist inference; closed `HeyHirTypes` enum; `test/regression_boolean_short_circuit.sh`, `test/gate_canonical_checked_returns.rb`, `test/gate_user_annotations_refused.rb`. **Phase 2–4:** Explicit HIR type-soundness checker pass independent of inference worklist; require verified functions (L3+) to have closed, monomorphic or parametrically checked HIR signatures with zero `dynamic` fallback unless explicitly guarded. |

### 5.2 Middle-End, MIR Analysis & Independent Verifier

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **HIR-to-MIR Semantic Lowering & SSA Construction** — `stdlib/HeyMirLowering.hey` (2,565), `HeyIr.hey` (1,218), `HeyMirSsa.hey` (436), `HeyMir.hey` (70); 4 files, **4,289 LOC** | Semantic mismatch between HIR and MIR (e.g., wrong evaluation order, dropped overflow/division-by-zero guard, inverted branch polarity, wrong short-circuit PHI, wrong capture semantics) means the MIR proved by `HeyMirVerify`/VCG does not match the source program's behavior. | `L1`–`L5` | `GippiPiTy` / Compiler Middle-End Team | **Existing:** Closed integer `HeyIr` opcodes (`OP_*`/`TERM_*`, zero string dispatch); Braun sealed-block SSA; `test/regression_value_semantics_falsification.sh` and `test/gate_differential_corpus.sh`. **Phase 2–5:** Define a formal small-step semantics for the verified MIR subset; differential interpreter/reference oracle comparing HIR vs. MIR execution on randomized tests; keep VC generation anchored to verified MIR opcodes (Phase 3). |
| **MIR Physical Selection, Liveness, Result ABI & Backend Prep** — `stdlib/HeyMirPhysical.hey` (4,759), `HeyMirWarnings.hey` (1,341), `HeyMirBackendPrep.hey` (1,277), `HeyMirResultAbi.hey` (1,220), `HeyMirLiveness.hey` (767), `HeyMirLinkPlan.hey` (486), `HeyTargetProfile.hey` (144), `HeyPhaseProfile.hey` (64); 8 files, **10,058 LOC** | Selecting an unboxed `i64` or `__mret` register-pair ABI for a value that can overflow `i64`, or miscomputing liveness/backend-prep attributes (`nocapture`/`readonly`), could corrupt values if not caught by `HeyMirVerify`. *(Partially untrusted: representation/SSA/ownership decisions are re-checked by `HeyMirVerify`, while ABI/link-plan metadata not re-checked by `HeyMirVerify` remains trusted.)* | `L1`–`L4` | `GippiPiTy` / Compiler Middle-End Team | **Existing:** `HeyMirVerify.hey` independently recomputes dominance, type/representation agreement, and liveness/ownership invariants; `test/gate_sysv_string_arguments.hey`, `test/gate_sysv_string_arguments_cross.hey`, `test/regression_mir_boxed_branch_dominance.sh`. **Phase 1–2:** Expand `HeyMirVerify.hey` to check every `HeyMirResultAbi` and `HeyMirBackendPrep` attribute emitted to LLVM so physical/prep passes become 100% untrusted producers. |
| **MIR Fact & Ownership Producers (Search/Planning)** — `stdlib/HeyMirFacts.hey` (4,187), `stdlib/HeyMirOwnership.hey` (5,205); 2 files, **9,392 LOC** | **Untrusted for MIR-verified invariants:** A bug in `HeyMirFacts` or `HeyMirOwnership` (wrong interval claim, premature Perceus reuse, invalid region escape, missing RC inc/dec) should be **rejected** by `HeyMirVerify.hey`. It can only cause a false `proved` claim if it coincides with a matching gap in `HeyMirVerify` or shared `HeyIntRanges`. | `L1`–`L2` (indirect via verifier gaps) | `GippiPiTy` / Compiler Middle-End Team | **Existing:** Architectural split: `HeyMirVerify.hey` independently re-derives ranges, borrow scopes, Perceus credits, and region lifetimes; `test/gate_ownership_memory_bounded.sh`, `test/gate_regions_corpus.sh`, `test/gate_box_temporary_release.sh`. **Phase 1–2:** Mutation-test `HeyMirVerify` by injecting deliberate soundness faults into `HeyMirFacts` / `HeyMirOwnership` output and asserting `HeyMirVerify` rejects 100% of them. |
| **Shared Machine-Integer Interval Algebra** — `stdlib/HeyIntRanges.hey` (**307 LOC**) | **High-leverage shared TCB risk:** Imported by *both* `HeyMirFacts.hey` and `HeyMirVerify.hey`. An unsound interval transfer (e.g., multiplication overflow in `hir_mul_range`, `INT64_MIN` negation, shift-left overflow at `right.max <= 62`, or signed bitwise-AND/OR bound bugs) corrupts *both* producer and verifier identically, allowing silent `i64` overflow or out-of-bounds BCE elimination on proved code. | `L1`–`L5` | `GippiPiTy` / Verification Team | **Existing:** Small, isolated 307-LOC pure-Heyon module. **Phase 1 (Immediate):** Exhaustive/property-based boundary testing (`INT64_MIN`, `INT64_MAX`, `-1`, `0`, `1`, shifts `0..63`) plus SMT equivalence check of every transfer function against 64-bit bitvector + mathematical-integer semantics. **Phase 4–5 (L5):** Mechanize `HeyIntRanges` soundness completely in Lean 4 and verify generated transfer rules against the Lean theorem. |
| **Independent Executable MIR Verifier** — `stdlib/HeyMirVerify.hey` (**6,633 LOC**) | Any missed check or unsound rule in SSA dominance, representation/type compatibility, cyclic interval fixpoints (`verify_acc_delta_range`), Perceus credit/uniqueness accounting, region-escape checks, or `L-ACT-37` blocking-call reachability admits ill-typed, use-after-free, or overflowing MIR into `HeyMirLlvm` while reporting valid MIR. | `L1`–`L5` | `GippiPiTy` / Verification Team | **Existing:** Mandatory gate before `HeyMirLlvm.hey` (`line 11785`), `HeyMirC.hey` (`line 2176`), `tools/hey_repl.hey` (`line 611`), and `tools/hey_selfc_pipeline.hey`; `make mir-boxed-dominance-smoke`, `make sanitize-smoke`. **Phase 1–2:** Split `HeyMirVerify.hey` into a minimal audited core kernel (<2,000 LOC) vs. diagnostic reporting; add negative-test corpus (malformed MIR mutants must fail); decouple from `HeyIntRanges.hey` or prove `HeyIntRanges` in Lean 4. |
| **Compiler-Owned Pure Prelude Algorithms** — `stdlib/HeyCollectionAlgos.hey` (287), `stdlib/HeyPureAlgos.hey` (251); 2 files, **538 LOC** | Compiled directly into user programs for `Core.merge`, `Core.sort`, `Text.join`, and UTF-8 stepping (with `extern fn text_byte_at_ext ... -> i64 range(0, 255)`). A bug or unchecked range annotation here falsifies proofs relying on prelude collection/string specifications. | `L1`–`L4` | `GippiPiTy` / Stdlib Team | **Existing:** Pure Heyon lowered through the same `HeyMirVerify -> HeyMirLlvm` pipeline. **Phase 2–3:** Verify `HeyCollectionAlgos` and `HeyPureAlgos` directly at L3 with contracts; audit every `extern fn ... range(...)` annotation against C runtime postconditions. |

### 5.3 Code Generation Backends, Driver & LLVM Toolchain

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **MIR-to-LLVM IR Emitter** — `stdlib/HeyMirLlvm.hey` (**11,888 LOC**) | Mis-lowering a verified MIR opcode into LLVM IR: emitting `nsw`/`nuw` on arithmetic that can wrap, wrong `!alias.scope`/`!noalias` metadata causing LLVM to reorder aliasing loads/stores, mis-lowering `compact16` vs. 32-byte `HeyValue` layouts, wrong `musttail` calling convention, or mishandling `__mret` multi-return pairs causes compiled machine code to diverge from proved MIR semantics. | `L1`–`L5` | `GippiPiTy` / Compiler Backend Team | **Existing:** Mandatory `HeyMirVerify.verify_module` gate before emission; explicit overflow/shift semantics in MIR (LLVM never invents language arithmetic); `test/check_llvm_parity.rb`, `test/check_llvm_header_abi.rb`, `test/check_llvm_intrinsic_abi.rb`, `test/regression_selfc_llvm_emitter.sh`, `make sanitize-smoke`. **Phase 1–4:** Add LLVM `opt -passes=verify` + Alive2 translation validation on critical MIR-to-LLVM lowering templates; add `--verify-safe-codegen` profile disabling aggressive `!noalias` speculation where unproved. |
| **Dev Tier-0 Native Codegen Backend** — `stdlib/HeyMirTier0.hey` (**1,762 LOC**) | Emitting incorrect Mach-O/ELF machine instructions under `heyon build --dev --tier0` would invalidate proofs if a user ran `--tier0` binaries under a `proved` claim. | `L1`–`L2` (dev builds only) | `GippiPiTy` / Compiler Backend Team | **Existing:** Explicitly scoped to `--dev --tier0` development builds; never used for release or product binaries. **Phase 1:** Hard-forbid `L2+` proof receipts from binding to `--tier0` outputs (`receipt.backend` must be `llvm`). |
| **GPU Kernel Codegen** — `stdlib/HeyGpuCodegen.hey` (**1,893 LOC**) | Incorrect lowering of `@gpu kernel fn` to MSL, NVPTX, AMDGCN, or SPIR-V (barrier omission, race condition, NaN/Inf violation of `L-LAN-18`, out-of-bounds buffer indexing) violates functional/memory-safety claims on GPU-accelerated code. | `L1`–`L4` (programs using `@gpu`) | `GippiPiTy` / GPU & Tensor Team | **Existing:** Explicit `Gpu.launch` never silently falls back to CPU; `L-LAN-18` finiteness check on output tensor buffers in `runtime/pal_gpu_kernel.c`. **Phase 1–3:** Receipt Assumption Ledger flags any `@gpu` kernel usage; L3+ verified code excludes `@gpu` kernels unless separately proved or listed as an explicit assumption. |
| **Bootstrap-Only C Emitter** — `stdlib/HeyMirC.hey` (**2,193 LOC**) | Miscompiling the compiler itself when regenerating `seed/` C sources (UB in emitted C, wrong integer promotion, mis-lowered struct copies) could introduce a compiler miscompilation during bootstrap. | `L1`–`L5` (indirect via bootstrap) | `GippiPiTy` / Compiler Backend Team | **Existing:** Invokes `HeyMirVerify.verify_module` (`line 2176`); bootstrap-only (retired from user-facing builds per `test/regression_public_native_c_retired.sh`); cross-checked by `test/gate_seed_fixed_point.rb` (P1/P2/P3 byte-identical seed + LLVM IR parity against reference pipeline). |
| **Compiler Driver, Pipeline & Runtime Cache** — `tools/hey_driver_pipeline.hey` (1,378), `hey_driver_runtime_cache.hey` (1,346), `hey_driver_targets.hey` (1,025), `hey_driver_cli.hey` (956), `hey_selfc_pipeline.hey` (672), `hey_codegen_stubs.hey` (652), `hey_codegen_sdk.hey` (586), `hey_driver_target_mgr.hey` (465), `hey_resolve_program.hey` (88), `hey_driver.hey` (12); 10 files, **7,180 LOC** | Serving a stale cached `.o`/`.bc`/executable when source or spec changed, passing mismatched `-mtriple`/`-data-layout`/ThinLTO flags, or skipping verification on a code path could link an unverified binary under a stale receipt. | `L1`–`L5` | `GippiPiTy` / Toolchain Team | **Existing:** Content-addressed source-graph hashes (`test/regression_hey_run_source_graph_cache.sh`, `test/regression_stale_build_rebuild.sh`, `tools/audit_run_cache_identity.hey`); deterministic `ZERO_AR_DATE=1` & `-ffile-prefix-map` builds. **Phase 1–3:** Proof receipts hash both input source-graph AND final linked binary SHA-256; verification mode fails closed on any cache hit without matching receipt digest. |
| **Upstream LLVM Toolchain (`clang`, `opt`, `llc`, `lld`, ThinLTO)** — External binary dependency (macOS seed: `Homebrew clang 23.1.7`; Linux Docker: Debian `trixie-slim` LLVM >= 19 / Alpine `3.23`; requires LLVM >= 16 for opaque `ptr` & `memory(read)`). Runs `-O2`/`-O3` and `-flto=thin` / `opt -module-summary -passes=thinlto-pre-link<O2>` (or `O3`). | Upstream LLVM miscompilation (wrong GVN/LICM/InstCombine/vectorization/ThinLTO cross-module inlining across `libhey_rt_thinlto.a` or `llc` register-allocation bug) breaks semantic preservation between verified LLVM IR and emitted machine code. | `L1`–`L5` | **Upstream LLVM Project**; pinning & qualification owned by `GippiPiTy` / Release Engineering | **Existing:** Slim hermetic codegen SDK (`tools/hey_codegen_sdk.hey`) bundles `opt`+`llc`+`lld` and checks `env -i PATH=/nonexistent`; `test/gate_darwin_thinlto_native_v2_exports.sh`, `test/check_llvm_parity.rb`. **Phase 1–3:** Pin exact LLVM version + SHA-256 in toolchain lockfile and record LLVM version, `-O` level, and ThinLTO status in every receipt; offer `--verify-opt=O0` / no-ThinLTO differential check mode for high-assurance builds. **Residual risk:** Upstream LLVM compiler bugs are **`accepted`** for general optimized native code (industry standard unless CompCert/CakeML backend is adopted). |
| **In-Process LLVM ORC LLJIT (REPL only)** — `runtime/pal_jit.c` (**345 LOC**) | Mis-materialization of session-entry LLVM IR (`-O0`) or symbol-resolution mismatch against host `hey-repl` process symbols. | `L1` (REPL sessions only) | `GippiPiTy` / Runtime Team | **Existing:** Linked **only** into `build/hey-repl`, never into compiled user binaries; runs at `-O0` (`LLVMCodeGenLevelNone`); `test/gate_repl_jit_aot_parity.sh`. **Phase 1:** REPL sessions cannot emit `L2+` release proof receipts. |

### 5.4 C OS PAL, Runtime & ABI Boundary (`runtime/` — 75 C/H/INC Files, 74,791 LOC)

Every `extern fn` in `stdlib/runtime_bindings/HeyPrelude.hey` (802 LOC) crosses from verified Heyon MIR into hand-written C11. A memory-safety, concurrency, or semantic bug in C can silently break any theorem proved at the Heyon level.

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **Runtime `extern fn` Bindings & ABI Identity Gate** — `stdlib/runtime_bindings/HeyPrelude.hey` (802), `tools/hey_abi_id.hey` (372), `runtime/hey_abi_id.h` (23), `runtime/hey_abi_assert.h` (41), `runtime/hey_abi_probe.c` (104); 5 files, **1,342 LOC** (+ `hey_abi_id.json`, 1 line) | Mismatched signature, borrow/purity annotation, `range(lo, hi)` postcondition, or `HeyValue` struct layout between `HeyPrelude.hey` and C runtime causes ABI corruption or unsound range assumptions in `HeyMirVerify`/VCG. | `L1`–`L5` | `GippiPiTy` / Compiler & Runtime Teams | **Existing:** `HEY_STDLIB_ARCHIVE_ABI_ID` (`f3c1f27f...`) hashes `HeyKind` enum, probed `HeyValue` layout, every `extern fn` signature, and `Version.current()`; enforced by `test/gate_abi_id_covers_exports.rb`, `test/check_llvm_header_abi.rb`, `test/check_llvm_intrinsic_abi.rb`. **Phase 2–3:** Every `extern fn` callable from verified code must carry an audited formal contract (pre/post/purity/effects) logged in the Receipt Assumption Ledger. |
| **Core Value, Slab Allocator, Regions, Containers, Strings, Bytes, BigInt & Errors** — `runtime/hey_rt_containers.c` (11,170), `hey_rt_internal.h` (3,153), `hey_rt_alloc.c` (2,847), `hey_rt_bigint.c` (2,402), `hey_rt_errors.c` (1,945), `hey_rt_strings.c` (1,626), `hey_runtime.h` (1,550), `hey_rt_bytes.c` (1,018), `hey_opt_sketch.h` (955), `hey_rt_callable.c` (645), `hey_str.h` (325), `hey_str.c` (291), `hey_runtime_internal.h` (95), `hey_runtime_bundle.c` (22), plus 3 member shims (`hey_rt_member_{core,containers,bigint}.c`, 21); 17 files, **28,065 LOC** | Heap corruption or use-after-free in 27-class slab allocator / Perceus RC / lexical regions; out-of-bounds write in `Array`/`Map`/AoS record containers; arithmetic bug in `hey_rt_bigint.c` violating mathematical integer laws; UB in C compiled with `-O3 -DNDEBUG`; or wrong error unwinding breaks memory safety and every proved functional property. | `L1`–`L5` | `GippiPiTy` / Runtime Team | **Existing:** Pure-Heyon migration deleted C stdlib duplicates (Invariant 18, `test/gate_zero_cruft_architecture.rb`); `-Wall -Wextra -Werror -std=c11`; `make sanitize-smoke` (ASan+UBSan+TSan); `test/gate_value_boundary_sanitiser.sh`, `test/gate_actor_record_reclaimed.sh`, `test/gate_tail_loop_forward_no_leak.sh`. **Phase 1–5:** Shrink C TCB further by migrating `hey_rt_bigint.c` and remaining container policy into verified pure-Heyon; fuzz C allocator/containers with libFuzzer + ASan/MSan; verify critical C allocator/RC invariants with CBMC/Kani-style C bounded verification or Lean C model. |
| **Concurrency Runtime: M:N Actor Scheduler, Fibers, Workers & Jobs** — `runtime/hey_rt_actors.c` (7,523), `hey_rt_workers_jobs.c` (3,682), `hey_rt_member_actors_jobs.c` (6); 3 files, **11,211 LOC** | Data race in lock-free mailboxes, missed atomic-RC freeze-on-share across actor boundaries, stackful fiber guard-page/context-switch bug, or `ulock`/`futex` lost wakeup violates actor isolation and immutable-value assumptions of proved actor handlers. | `L1`–`L5` (concurrent programs) | `GippiPiTy` / Runtime Team | **Existing:** TSan CI (`make sanitize-smoke`), `test/gate_actor_box_leak.sh`, `test/gate_actor_failure_containment.sh`, `test/gate_safepoint_stack_limit.sh`, `test/gate_v011_actor_netpoller_and_fibers.sh`. **Phase 2–4:** Model-check lock-free mailbox and freeze-on-share state machine (TLA+/CDSChecker/GenMC); enforce L3+ sequential proofs on pure/isolated functions first before lifting to multi-actor protocols. |
| **OS PAL: FS/IO, Process/Env, Net/TLS, Web & Crypto** — `runtime/pal_net_tls.c` (5,882), `pal_web.c` (3,711), `pal_fs_io.c` (2,513), `pal_process_env.c` (1,791), `hey_runtime_web_shard_loop.inc` (1,425), `hey_runtime_web_uring.inc` (1,260), `pal_crypto.c` (821), `hey_openssl_abi.h` (269), plus 3 member shims (`hey_rt_member_{io_fs_proc,net_web,tls_crypto}.c`, 18); 11 files, **17,690 LOC** | Buffer over-read/write in `io_uring`/kqueue/epoll reactor or HTTP/TLS shim, wrong TLS certificate verification callback, or broken `pal_crypto.c` primitive corrupts process memory or violates security properties. | `L1`–`L4` (I/O, net, crypto programs) | `GippiPiTy` / Runtime Team | **Existing:** Narrow syscall-only PAL rule (`docs/humans/runtime-boundary.md`), `test/gate_web_bound_capture_isolation.sh`, `test/gate_web_bound_resource_isolation.sh`, `test/gate_flat_memory_web_handler.sh`, `test/gate_checked_stdout_write.sh`. **Phase 2–3:** Pure verified modules (`L3+`) are statically barred from invoking I/O PAL unless effects are explicitly declared; audit `pal_crypto.c` and TLS verification paths independently. |
| **Windows Platform PAL** — `runtime/hey_windows_schannel.c` (605), `hey_windows_platform.c` (177), `hey_windows_http.c` (175), `hey_windows_native_receipt.c` (160), `hey_windows_component_receipt.c` (156), `hey_windows_process.c` (145), `hey_windows_iocp.c` (141), `hey_windows_launch_probe.c` (37), `hey_windows_managed.c` (35), plus 6 headers (`hey_windows_*.h`, 231); 15 files, **1,862 LOC** | Windows-only Schannel TLS, IOCP completion, or process-spawning memory/handle bug causes Windows executions to diverge from Linux/macOS verified behavior. | `L1`–`L4` (Windows targets) | `GippiPiTy` / Windows Platform Maintainer | **Existing:** Isolated behind platform-specific `hey_windows_*` units; Windows native verification scripts (`tools/windows/hey-windows-native-verify.ps1`). **Phase 2–3:** Include target triple in receipts; run Windows ASan/verifier gates before claiming cross-platform L2–L4 parity. |
| **Tensor & GPU Kernel Runtime PAL** — `runtime/pal_tensor_metal_cuda.inc` (1,727), `pal_tensor_api.inc` (1,606), `pal_tensor.c` (1,484), `pal_tensor_ops.inc` (1,254), `pal_tensor_graph.inc` (956), `pal_tensor_matmul.inc` (929), `pal_gpu_kernel.c` (800), `pal_tensor_policy.inc` (432), `hey_rt_member_tensor.c` (6); 9 files, **9,194 LOC** | Out-of-bounds tensor stride indexing, misaligned shared-memory Metal/CUDA buffer binding, or floating-point rounding/NaN discrepancy invalidates numeric or memory-safety proofs in tensor/ML programs. | `L1`–`L4` (programs importing `Tensor`/`Gpu`) | `GippiPiTy` / GPU & Tensor Team | **Existing:** Isolated into `hey_rt_member_tensor.c` so non-Tensor binaries link zero tensor/GPU code; `L-LAN-18` finiteness enforcement. **Phase 2–3:** Disclose Tensor/GPU runtime usage in Receipt Assumption Ledger; keep L3–L5 core proofs independent of GPU floating-point non-determinism unless explicitly modeled. |
| **Launcher, Fast-Run Cache & Platform Headers** — `runtime/hey_driver_platform.h` (1,739), `hey_run_fast.c` (1,325), `hey_xz_boot.h` (645), `driver_common.c` (240), `hey_cli_driver.c` (178), `hey_sha256.h` (163), `compiler_input_directory.h` (93), `hey_brand.h` (31), `hey_cli_driver.h` (20), `driver_common.h` (15), mobile probes (`hey_{android,ios}_probe.{c,h}`, 52); 13 files (excluding ABI files above), **4,501 LOC** | Bug in `hey_run_fast.c` content-addressed run cache or `hey_sha256.h` executes a stale cached binary instead of the freshly verified artifact, or mangles CLI verification flags. | `L1`–`L5` | `GippiPiTy` / Toolchain Team | **Existing:** `test/regression_hey_run_source_graph_cache.sh`, `tools/audit_run_cache_identity.hey`, SHA-256 test coverage. **Phase 1–3:** Verification CLI (`heyon verify`) executes directly against explicit artifact digests without fast-run cache shortcuts; verify `hey_sha256.h` against NIST CAVP test vectors in CI. |

### 5.5 C Bootstrap Seed & "Trusting Trust" Boundary

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **Cold-Start C11 Bootstrap Driver & Bootstrap Tools** — `bootstrap.c` (1,089), `tools/hey_bootstrap_cache.hey` (978), `tools/hey_bootstrap_seed.hey` (789), `tools/hey_bootstrap.hey` (689); 4 files, **3,545 LOC** (plus `hey_driver_platform.h`, `hey_xz_boot.h`, `hey_sha256.h` in `runtime/`) | Bypassing `HEY_BUILD_VERIFY_FIXPOINT` (e.g., `=0`), corrupting seed decompression/SHA-256 verification, or accepting a foreign host compiler binary from outside the checkout environment could silently build a compromised compiler. | `L1`–`L5` | `GippiPiTy` / Release Engineering | **Existing:** Zero-dependency C11 bootstrap (`cc -O2 -std=c11 bootstrap.c`); verifies `seed/SHA256SUMS` before compiling; strict checkout-environment guard (`boot_setup_checkout_env`, `test/gate_seed_checkout_environment.rb`); default `HEY_BUILD_VERIFY_FIXPOINT=1` enforces LLVM IR SHA-256 equality (`first_ll == second_ll`) and deletes non-fixpoint products (`tools/hey_bootstrap_cache.hey:738-744`). **Phase 1:** Receipt must record `fixpoint: "verified"`; reject `fixpoint: "not-run"` for L2+ release receipts. |
| **Committed C Bootstrap Seed ("Trusting Trust")** — `seed/hey_selfc_pipeline.c.tar.xz` (6,918,268 B compressed / 72,003,470 B C), `seed/hey_resolve.c.tar.xz` (1,844,856 B compressed / 19,863,557 B C), `seed/manifest.json`, `seed/seed.env`, `seed/SHA256SUMS` (**~87.61 MiB generated C**) | **Ken Thompson "Trusting Trust" attack:** A trojan embedded in the ~87.6 MiB generated C seed (or in the host C compiler that compiles `seed/`) could perpetuate itself across self-hosting stages while remaining invisible in `stdlib/Hey*.hey` — e.g., silently making `HeyMirVerify` or the future Certificate Checker return `ok` on backdoored code. **Crucial caveat:** Heyon's existing `stage2 == stage3` fixpoint (`test/gate_seed_fixed_point.rb` byte-identical seed + `HEY_BUILD_VERIFY_FIXPOINT=1` LLVM IR fixpoint) proves *determinism and reproducibility*, **NOT** absence of a self-reproducing trojan. | `L1`–`L5` | `GippiPiTy` / Security & Release Engineering | **Existing:** `test/gate_seed_fixed_point.rb` (sandboxed clang-only P1->P2->P3 byte-for-byte seed equality + LLVM parity), `test/gate_seed_abi_current.rb`, `test/gate_seed_single_unit.rb`, `test/gate_seed_phase_receipts.rb`, plus ML-DSA-65 / SLH-DSA post-quantum signing of release checksums (`docs/humans/security/PQ_RELEASE_SIGNING.md`). **Phase 3–5:** Periodically run **Diverse Double-Compiling (DDC)** (Wheeler) rebuilding `seed/` with independent C compilers (`clang` vs. `gcc`) across independent architectures (`darwin-arm64` vs. `linux-x64`) and comparing emitted LLVM IR; keep the Phase 5 **Certificate Checker** buildable from a tiny, separately auditable source path (e.g., standalone minimal C/Rust/Lean reference checker) so a compromised Heyon compiler cannot forge proof verification! **Residual risk:** Host C compiler / historical seed provenance prior to DDC audit is **`accepted`** with explicit disclosure in build provenance. |

### 5.6 Native Extensions, FFI & External Platform Libraries

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **Native ABI v2 FFI Bridge & Generator** — `runtime/pal_ffi.c` (1,527), `runtime/hey_native_abi.h` (228), `tools/hey_native_generate.hey` (960), `stdlib/Native.hey` (51); 4 files, **2,766 LOC** | Lock-free registry race during `Native.open`/`Native.close`, wrong descriptor tag marshalling, leaking `HEY_NATIVE_FUNCTION_HEY_ABI` (tag 9, REPL-only) to untrusted packages, or bypassing `L-ACT-37` blocking checks corrupts Heyon heap/scheduler invariants. | `L1`–`L5` (programs using `Native`) | `GippiPiTy` / Runtime & Ecosystem Team | **Existing:** Zero `HeyValue` layout exposure in ABI v2; `seq_cst` sharded `active_calls` drain before `dlclose`; `Native.open` rejects tag 9 outside compiler-emitted REPL libraries; compile-time (`HeyMirVerify.hey` `L-ACT-37`) + runtime blocking-call rejection; `hey.native.lock.json` canonical manifest hashing; `test/gate_native_type_source_matrix.rb`, `test/gate_native_type_result.rb`, `test/gate_native_string_conversion.rb`. **Phase 1–3:** Disclose every loaded native extension (`hey.native.lock.json` hash + symbol) in the Receipt Assumption Ledger. |
| **Third-Party Native Extensions (`.so`/`.dylib`/`.dll`)** — External package C/C++/Rust binaries loaded via `Native.open` / static ABI v2 bridges | Arbitrary unsafe native code runs in the same virtual address space as the Heyon runtime. A buffer overflow, use-after-free, data race, or lying `thread_safe`/`blocking` manifest flag in a 3rd-party extension can silently overwrite arbitrary Heyon memory and falsify **every** proved invariant. | `L1`–`L5` (any process loading the extension) | **Package Author & Application Maintainer** | **`accepted` (with mandatory disclosure & downgrade):** Heyon cannot verify arbitrary compiled native binaries loaded into process memory. **Mitigation:** Any module importing `Native` or linking a static native bridge **cannot** claim unqualified `proved` — the Receipt Assumption Ledger MUST list each extension's `hey.native.lock.json` hash as an unverified external trust assumption (`proved_with_assumptions`). High-assurance deployments isolate untrusted native code in separate OS processes (`Process` / IPC). |
| **External Crypto, TLS & GPU Platform Libraries** — OpenSSL 3 (`runtime/hey_openssl_abi.h` `dlopen("libssl.so.3")` / `-lssl -lcrypto`), Apple `Network.framework` / `Security` / `CoreFoundation`, Windows `Schannel`, Apple `Metal` / `libobjc`, NVIDIA `libcuda.so.1` | Vulnerability, ABI drift across dynamically loaded `libssl.so.3` / `libcuda.so.1`, or memory corruption in vendor crypto/TLS/GPU driver libraries breaks process integrity or cryptographic guarantees. | `L1`–`L4` (programs using TLS, Crypto, or GPU) | **Upstream OS / Library Vendors** (OpenSSL, Apple, Microsoft, NVIDIA); ABI binding owned by `GippiPiTy` / Runtime Team | **Existing:** Clean-room `hey_openssl_abi.h` with explicit symbol resolution; zero GPU library linkage in non-Tensor binaries. **Phase 1–3:** Record dynamically resolved library versions/sonames in runtime diagnostics and Receipt Assumption Ledger when crypto/TLS/GPU capabilities are used. **Residual risk:** Bugs inside upstream vendor TLS/crypto/GPU binaries are **`accepted`** (mitigated operationally via OS/vendor security patching and CVE tracking). |

### 5.7 Future Formal Verification Components (Phases 1–5)

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **Verification Condition (VC) Generator** — *Planned Phase 2–3* (e.g., `stdlib/HeyMirVcGen.hey`, 0 LOC at `3071f91`) | Mis-encoding Heyon MIR semantics into SMT-LIB / logic formulas — e.g., modeling `i64` as unbounded math integers without overflow side-conditions, dropping loop-invariant preservation obligations, mis-translating short-circuit evaluation, or omitting frame/aliasing conditions — makes invalid programs produce `UNSAT` VCs and falsely report `proved`. | `L3`, `L4` | `GippiPiTy` / Verification Team | **Planned Phase 2–3:** Keep VC generation small, purely functional, and anchored directly to verified closed-opcode MIR (`HeyMirVerify` output); maintain a mandatory **unsoundness-regression suite** (known-buggy programs that MUST yield counterexamples, never `proved`); cross-validate VC semantics against an executable MIR reference interpreter. **Phase 5:** Formally specify VC soundness in Lean 4 for the core MIR fragment. |
| **External SMT Solvers (Z3 / cvc5)** — *Planned Phase 3* (external binaries; 0 LOC in repo at `3071f91`) | A soundness bug in Z3 or cvc5 (returning `unsat` on a satisfiable VC, e.g., in bitvector, nonlinear integer, or quantifier instantiation theories) directly falsifies a `proved` claim **while the solver is trusted (Phase 3 / L3)**. | **`L3` (Trusted in Phase 3)**; **`L4` (UNTRUSTED in Phase 5)** | **Upstream Z3 / cvc5 Maintainers**; version pinning & orchestration owned by `GippiPiTy` / Verification Team | **Phase 3 (L3 Mitigation):** Pin exact solver versions & SHA-256 digests; run deterministic seeds/options; support **portfolio cross-checking** (require both Z3 and cvc5 to agree `unsat` for critical obligations); restrict default VC logic to well-tested decidable fragments (`QF_BV`, `QF_LIA`) where possible. **Phase 5 (L4 Elimination from TCB):** Require solvers to emit machine-checkable proof certificates (e.g., Alethe/LFSC) validated by the standalone Heyon Certificate Checker, removing Z3 and cvc5 completely from the TCB! |
| **Standalone Heyon Proof Certificate Checker** — *Planned Phase 5* (small standalone kernel, target <3,000 LOC; 0 LOC at `3071f91`) | A soundness bug in proof-rule checking (congruence, resolution, linear arithmetic Farkas/LIA certificates, bitvector bit-blasting checks) accepts an invalid proof certificate from a buggy or malicious solver. | `L4` | `GippiPiTy` / Verification Team | **Planned Phase 5:** Keep checker minimal, dependency-free, and strictly separate from VC search heuristics; build & cross-check via an independent implementation (e.g., Carcara/Lean reference checker) so a Heyon compiler bug cannot simultaneously corrupt proof checking; prove core checker soundness rules in Lean 4 (`L5`). |
| **Lean 4 Kernel & Heyon-to-Lean Bridge** — *Planned Phase 4–5* (external Lean 4 toolchain + bridge; 0 LOC in repo at `3071f91`) | (1) Bug in the Lean 4 C++ kernel or reduction engine; (2) semantic gap in the Heyon-to-Lean extraction/specification bridge where the Lean theorem proves a property of a model that does not match the actual compiled Heyon code; (3) accidental use of `sorry` or unsound `axiom`. | `L5` | **Upstream Lean FRO** (kernel); `GippiPiTy` / Verification Team (Heyon-to-Lean bridge) | **Planned Phase 4–5:** Reject any Lean environment with `#print axioms` containing `sorryAx` or unapproved axioms (allow only standard `propext`, `Classical.choice`, `Quot.sound` unless explicitly listed in the Assumption Ledger); cross-check exported `.olean` proof terms with an independent external Lean kernel checker (e.g., `lean4checker` / `nanoda`); bind Lean theorem hash to Heyon MIR/spec-lock hash inside receipts. |
| **Proof Receipt, Spec-Lock & PQ Signature Verifier** — `tools/hey_pq_sign.hey` (**1,006 LOC**) + *Planned Phase 1–5* receipt/spec-lock schema (`heyon-verify-receipt-v1`) | Replay of an old receipt against modified source/spec, hash collision/canonicalization ambiguity (non-canonical JSON allowing field-injection), unpinned trust root, or failure to verify `expires_at`/`monotonic_version` allows an unverified binary to masquerade as `proved`. | `L1`–`L5` | `GippiPiTy` / Security & Verification Team | **Existing:** `heyon-sig-v1` domain-separated LF-delimited canonical signing with **ML-DSA-65 (FIPS 204)** and offline **SLH-DSA (FIPS 205)** key rotation against pinned `heyon-trust-root-v1` (`docs/humans/security/PQ_RELEASE_SIGNING.md`). **Phase 1–3:** Bind `source_graph_sha256`, `spec_lock_sha256`, `mir_sha256`, `binary_sha256`, `abi_id`, and the full Assumption Ledger inside the signed canonical receipt payload (Section 6). |

### 5.8 Specification, Human Process & Physical Execution Boundary

| Component & Repo Paths (Measured LOC) | What Bug Could Make a `proved` Claim False | Levels Affected | Owner | Mitigation (Existing + Planned Phase 1–5) or `accepted` Risk |
| --- | --- | --- | --- | --- |
| **Specification Gap (Formal Spec vs. Real-World Intent)** — User/stdlib specification files & `specs/` | The formal specification is mathematically satisfied by the code, yet fails to capture the real business, security, or safety requirement (e.g., proving a sorting function preserves length without proving permutation or sortedness). | `L1`–`L5` | **Human Spec Author & Domain Reviewer** | **`accepted` (inherent limit of formal verification) with process controls:** Formal proof cannot validate unformalized human intent. **Mitigation:** Mandatory human review of `spec-lock` files separate from implementation diffs; executable property/metamorphic tests (`L1`) and human-readable spec summaries (`heyon explain`) to validate spec fidelity against domain expectations. |
| **Vacuity & Inconsistent Preconditions / Axioms** — Spec declarations (`requires`, `axiom`, `type` invariants) | A contradictory precondition (`requires x > 0 and x < 0`) or mutually inconsistent axioms (`axiom A; axiom !A`) makes `false -> P` trivially provable for *any* postcondition `P`, producing a technically valid yet meaningless `proved` verdict. | `L3`–`L5` | `GippiPiTy` / Verification Team (detector) & **Human Spec Reviewer** | **Planned Phase 2–3:** Mandatory **vacuity / satisfiability sanity check** on every verified function: query the solver for `SAT(axioms ∧ preconditions)` (and reachability of postcondition paths); flag any unsatisfiable precondition or dead contract branch as `vacuous_error` (refuse `proved`). Record `vacuity_check: "passed"` in every receipt. |
| **Unchecked `assume` / `admit` / `sorry` Escape Hatches** — Source annotations & external contract stubs | An engineer or tool inserts an `assume`, `admit`, or Lean `sorry` to unblock a proof, turning an unproved obligation into a silent premise that masks a real bug. | `L2`–`L5` | **Code Author, Reviewer & Release Gate** | **Planned Phase 1–5:** Zero silent escape hatches. Every `assume`, `admit`, `sorry`, or unverified `extern` contract is collected mechanically by the compiler/verifier into the **Receipt Assumption Ledger** (Section 6). Any non-empty assumption list automatically downgrades verdict status from `proved` to `proved_with_assumptions`; CI release gates fail on unapproved assumptions. |
| **AI Spec Gaming & Reward Hacking** — AI coding / proof agents authoring code, specs, or harnesses | An AI agent asked to "make verification pass" weakens a postcondition to `true`, strengthens a precondition to `false`, replaces an assertion with `assume`, alters the test harness, or shadows an operator so the proof passes trivially while violating user intent. | `L1`–`L5` | **Human Maintainer & CI Policy Owner** | **Planned Phase 1–3:** **Spec-Lock Separation:** lock human-approved specification hashes (`spec_lock_sha256`) in a read-only/CODEOWNERS-protected manifest; CI rejects any agent commit that mutates locked specs, adds `assume`/`admit`, or drops obligations without explicit human re-signoff. Combine with automated vacuity checks and mutation-testing of specs (corrupt implementation -> proof MUST fail). |
| **OS Kernel, Syscalls, CPU Hardware & Physical Faults** — Host Linux/macOS/Windows kernels, CPU microarchitecture, DRAM | CPU silicon errata, speculative-execution side channels, DRAM bit-flips (rowhammer/cosmic rays), or OS kernel memory/scheduler/filesystem bugs violate the hardware/OS execution model assumed by compiled binaries. | `L1`–`L5` | **OS & Hardware Vendors**; operational risk owned by **System Operator** | **`accepted`:** Hardware correctness and host OS kernel integrity lie outside the Heyon language/compiler TCB. Mitigated operationally outside Heyon via ECC memory, patched kernels, hardware isolation/sandboxing, and defense-in-depth runtime monitoring. |

---

## 6. Receipt Assumption Ledger Contract (`heyon-verify-receipt-v1`)

To enforce Rule #3 ("zero silent trust"), every verification run at `L1`–`L5` MUST emit a canonical JSON receipt (`heyon-verify-receipt-v1`), optionally wrapped in a post-quantum `heyon-sig-v1` signature envelope (`tools/hey_pq_sign.hey`).

### 6.1 Hard Disclosure Rules

1. **Verdict downgrade rule:** `verdict` MAY be `"proved"` **if and only if**:
   - every required obligation has status `"proved"`,
   - `assumptions.assumes`, `assumptions.admits`, `assumptions.unverified_externs`, and `assumptions.native_extensions` are all **empty** (`[]`),
   - `vacuity_check.status == "passed"`,
   - `toolchain.bootstrap_fixpoint == "verified"`, and
   - `toolchain.backend == "llvm"` (never `tier0` or `repl-jit`).
   Otherwise, if all checked obligations passed modulo disclosed premises, the highest permitted verdict is `"proved_with_assumptions"`.
2. **No silent stripping:** Deleting or filtering entries from `assumptions` invalidates the cryptographic binding between `source_graph_sha256`, `mir_sha256`, and `receipt_sha256`.
3. **Spec-lock immutability:** `spec_lock_sha256` hashes the canonical parsed specifications (including resolved `(unit_id, node_id)` bindings and operator table hash) independently of implementation bodies, so AI or automated refactors cannot silently weaken specifications.
4. **Phase 3 vs. Phase 5 solver disclosure:** In Phase 3 (`L3`), `solver.trusted_in_tcb` MUST be `true`. Only when `certificate.checked == true` via the standalone Heyon Certificate Checker (Phase 5 / `L4`) may `solver.trusted_in_tcb` be `false`.

### 6.2 Canonical Receipt Schema (`heyon-verify-receipt-v1`)

```json
{
  "schema": "heyon-verify-receipt-v1",
  "verdict": "proved | proved_with_assumptions | failed | vacuous_error",
  "assurance_level": "L1 | L2 | L3 | L4 | L5",
  "artifact": {
    "source_graph_sha256": "<64-hex>",
    "spec_lock_sha256": "<64-hex>",
    "operator_table_sha256": "<64-hex>",
    "mir_sha256": "<64-hex>",
    "llvm_ir_sha256": "<64-hex>",
    "binary_sha256": "<64-hex>",
    "target_triple": "arm64-apple-darwin | x86_64-unknown-linux-gnu | ...",
    "value_layout": "compact16 | wide32"
  },
  "toolchain": {
    "heyon_version": "0.1.14",
    "heyon_commit": "3071f91283096e67820b0e598c7eab2bc4f7e0bb",
    "pipeline_sha256": "<64-hex>",
    "stdlib_abi_id": "f3c1f27f2fa544614041aadaeeb91a3bbb47f984dc5c9f8936678ce856408c65",
    "bootstrap_fixpoint": "verified | not-run",
    "backend": "llvm",
    "llvm_version": "<exact clang/opt/llc version string>",
    "llvm_opt_level": "-O0 | -O2 | -O3",
    "thinlto_enabled": true,
    "mir_verifier": {
      "module": "stdlib/HeyMirVerify.hey",
      "sha256": "<64-hex>",
      "int_ranges_sha256": "<64-hex>",
      "status": "passed"
    }
  },
  "verification_engines": {
    "vc_generator": {
      "version": "<semver-or-null>",
      "sha256": "<64-hex-or-null>"
    },
    "smt_solvers": [
      {
        "name": "z3 | cvc5",
        "version": "<exact version>",
        "binary_sha256": "<64-hex>",
        "logic": "QF_BV | QF_LIA | ...",
        "timeout_ms": 10000,
        "seed": 0,
        "trusted_in_tcb": true
      }
    ],
    "certificate_checker": {
      "enabled": false,
      "checker_version": null,
      "checker_sha256": null,
      "certificate_sha256": null,
      "checked": false
    },
    "lean4": {
      "enabled": false,
      "toolchain": null,
      "external_checker": null,
      "axioms_used": []
    }
  },
  "vacuity_check": {
    "status": "passed | failed | not-applicable",
    "checked_preconditions": 0,
    "vacuous_sites": []
  },
  "assumptions": {
    "assumes": [
      { "unit": "src/foo.hey", "line": 42, "expr": "<canonical expr>", "reason": "<human rationale>" }
    ],
    "admits": [],
    "axioms": [],
    "unverified_externs": [
      { "symbol": "hey_llvm_text_byte_at_boxed_i64", "contract": "range(0, 255)", "source": "stdlib/HeyPureAlgos.hey:4" }
    ],
    "native_extensions": [
      { "package": "<name>", "lock_sha256": "<64-hex>", "descriptor": "<symbol>", "blocking": false, "thread_safe": true }
    ],
    "gpu_kernels": [],
    "platform_libraries": ["libssl.so.3 | Network.framework | Schannel"]
  },
  "spec_governance": {
    "spec_author_kind": "human | ai-assisted | ai",
    "human_reviewer": "<id-or-null>",
    "spec_lock_approved_at": "<RFC3339-or-null>"
  },
  "obligations": [
    { "id": "<unit::fn::ob>", "kind": "requires | ensures | invariant | bounds | l_act_37", "status": "proved | assumed | timeout | counterexample" }
  ],
  "signature_envelope_ref": "heyon-sig-v1 (ML-DSA-65 / SLH-DSA)"
}
```

---

## 7. Appendix: Complete Measured `runtime/` Inventory (`3071f91`)

Exact `wc -l` breakdown of all **75 C/H/INC source files (74,791 LOC)** plus `hey_abi_id.json` (1 line) in `/Users/jthomas/dev/heyon/runtime/` at commit `3071f91`:

- **`runtime/*.c` (43 files, 55,594 LOC):**
  `hey_rt_containers.c` (11,170), `hey_rt_actors.c` (7,523), `pal_net_tls.c` (5,882), `pal_web.c` (3,711), `hey_rt_workers_jobs.c` (3,682), `hey_rt_alloc.c` (2,847), `pal_fs_io.c` (2,513), `hey_rt_bigint.c` (2,402), `hey_rt_errors.c` (1,945), `pal_process_env.c` (1,791), `hey_rt_strings.c` (1,626), `pal_ffi.c` (1,527), `pal_tensor.c` (1,484), `hey_run_fast.c` (1,325), `hey_rt_bytes.c` (1,018), `pal_crypto.c` (821), `pal_gpu_kernel.c` (800), `hey_rt_callable.c` (645), `hey_windows_schannel.c` (605), `pal_jit.c` (345), `hey_str.c` (291), `driver_common.c` (240), `hey_cli_driver.c` (178), `hey_windows_platform.c` (177), `hey_windows_http.c` (175), `hey_windows_native_receipt.c` (160), `hey_windows_component_receipt.c` (156), `hey_windows_process.c` (145), `hey_windows_iocp.c` (141), `hey_abi_probe.c` (104), `hey_windows_launch_probe.c` (37), `hey_windows_managed.c` (35), `hey_runtime_bundle.c` (22), `hey_android_probe.c` (10), `hey_ios_probe.c` (10), `hey_rt_member_containers.c` (8), `hey_rt_member_core.c` (8), `hey_rt_member_io_fs_proc.c` (7), `hey_rt_member_actors_jobs.c` (6), `hey_rt_member_tensor.c` (6), `hey_rt_member_tls_crypto.c` (6), `hey_rt_member_bigint.c` (5), `hey_rt_member_net_web.c` (5).
- **`runtime/*.h` (24 files, 9,608 LOC):**
  `hey_rt_internal.h` (3,153), `hey_driver_platform.h` (1,739), `hey_runtime.h` (1,550), `hey_opt_sketch.h` (955), `hey_xz_boot.h` (645), `hey_str.h` (325), `hey_openssl_abi.h` (269), `hey_native_abi.h` (228), `hey_sha256.h` (163), `hey_runtime_internal.h` (95), `compiler_input_directory.h` (93), `hey_windows_iocp.h` (60), `hey_windows_platform.h` (59), `hey_abi_assert.h` (41), `hey_windows_http.h` (35), `hey_windows_schannel.h` (33), `hey_brand.h` (31), `hey_windows_process.h` (27), `hey_abi_id.h` (23), `hey_cli_driver.h` (20), `hey_windows_managed.h` (17), `hey_android_probe.h` (16), `hey_ios_probe.h` (16), `driver_common.h` (15).
- **`runtime/*.inc` (8 files, 9,589 LOC):**
  `pal_tensor_metal_cuda.inc` (1,727), `pal_tensor_api.inc` (1,606), `hey_runtime_web_shard_loop.inc` (1,425), `hey_runtime_web_uring.inc` (1,260), `pal_tensor_ops.inc` (1,254), `pal_tensor_graph.inc` (956), `pal_tensor_matmul.inc` (929), `pal_tensor_policy.inc` (432).
- **Other (1 file, 1 line):** `hey_abi_id.json` (1).

---

## 8. Cross-References

- [Compiler pipeline](../compiler-pipeline.md)
- [The runtime boundary: pure-Heyon stdlib over a thin C OS PAL](../runtime-boundary.md)
- [Verification Manifest](../verification.md)
- [Post-Quantum Release & Registry Signing (ML-DSA-65 + SLH-DSA)](../security/PQ_RELEASE_SIGNING.md)
- [Native package extensions](../../developers/native-extensions.md)
