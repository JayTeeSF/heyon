# Compiler phases

Heyon compiles every `.hey` and `.heyx` program, standard library module, spec, LSP query, and interactive `heyon` prompt entry through one eight-stage pipeline driven by Heyon's pure-Heyon compiler driver (`heyon build-self`, `tools/hey_selfc_pipeline.hey`):

```text
source files (.hey / .heyx) + import graph
  -> 1. HeyXFrontend (1:1 spans + content cache) -> HeyTokens + lossless HeySyntaxTree
  -> 2. 67-kind Core AST + numeric (unit_id, node_id) resolution (HeyProgramResolution, stdlib-isolated .heymod cache)
  -> 3. Typed Tree HIR + #TypeTuple call-instance typing (HeyHir + HeyHirInference)
  -> 4. Braun sealed-block MIR-SSA (closed integer HeyIr opcodes) + interval/guard/escape facts (HeyMirSsa + HeyMirFacts)
  -> 5–6. Layer 2 carrier/borrow workers, tuple/scalar replacement (SROA), fused single-probe Map upsert, musttail, SIMD reductions (HeyMirPhysical)
  -> 7. Zero-RC borrows, zero-copy actor last-use moves, Perceus reuse, lexical scope arenas (HeyMirLiveness + HeyMirOwnership)
  -> 8. Independent verifier (HeyMirVerify: SSA, RC, regions, L-ACT-37 blocking check)
        -> HeyMirLlvm + cached ThinLTO OS PAL (pal.bc) + hermetic llc/lld
        -> or pure-Heyon Tier-0 Mach-O/ELF dev codegen (--dev --tier0)
```

`HeyProgramResolution` admits source through `HeySyntaxTree` (integer parser frames) and `HeyHirStatements` (integer statement plans), retaining Core AST nodes and numeric resolution facts in one admitted snapshot. Legacy statement-tree `.ast`/`.syntax` sidecars, text-IR scanners, `STRING_TABLE_LOOKUP` blobs, and the C syntax-tree interpreter are retired.

## Stage ownership

| Stage | Decides | Must not decide |
|---|---|---|
| Operator schema | spelling, forms, precedence, associativity, overridability, lowering contract | runtime control flow for a particular program |
| `.heyx` & Tokenizer (`HeyXFrontend`, `HeyTokens`) | template lowering with 1:1 spans, token boundaries, and longest match | prefix versus infix meaning |
| Parser & Core AST (`HeySyntaxTree`, `HeyFinalSyntaxNodes`) | grammar form, precedence, associativity, destructuring, post-parse `elsif` / `case` desugaring | which imported declaration a name denotes |
| Resolver (`HeyNames`, `HeyProgramResolution`) | numeric `(unit_id, node_id)` bindings, module surfaces, receiver/operator binding, warnings | precedence or associativity |
| Typed Tree HIR (`HeyHir`, `HeyHirInference`) | monotone flow inference, `#TypeTuple` call-instance typing, `Result<T>` payloads | raw source text parsing or identifier-spelling heuristics |
| MIR-SSA & Lifetimes (`HeyMirSsa`..`HeyMirOwnership`) | closed integer `HeyIr` opcodes, `O(log N)` callable/protocol tables, range & cyclic `IntArray` bounds, `InlineInt`, SROA, fused `Map` upsert, zero-copy actor last-use moves, Perceus reuse, regions | different arithmetic semantics from HIR |
| Verifier & Backends (`HeyMirVerify`, `HeyMirLlvm`, Tier-0) | independent SSA/RC/borrow/region check + `L-ACT-37` blocking check; `--warn-boxed` and `[secret_equality]` warnings; LLVM `.ll`/`.bc` + hermetic `llc`/`lld` or fast `--dev --tier0` native objects | reinterpreting source or inventing semantics |

## Inspect admission, timings, and ownership

```sh
./bin/heyon phase admit app.hey -o build/app.admitted.json
./bin/heyon phase hir build/app.admitted.json -o build/app.hir
./bin/heyon phase mir build/app.hir -o build/app.mir
./bin/heyon phase llvm build/app.mir -o build/app.ll
./bin/heyon phase build build/app.mir -o build/app
./bin/heyon phase run build/app.mir -- argument
```

Each phase consumes the previous phase's artifact. `admit` writes the `hey-admitted-program` v6 record: the admitted dependency graph, every unit's held bytes and digest, the resolution, and the producer (Heyon release and syntax/resolver schemas). `hir` lowers that record and writes a `hey-hir-artifact` v1; `mir` lowers that to a verified `hey-mir-artifact` v1; `llvm`, `build`, and `run` verify and lower that MIR artifact. Each phase checks its input's format, version, producer, and source identity before running and reads no source, so an edit after `admit` does not change the later artifacts.

For day-to-day performance and ownership inspection without dumping raw MIR:

- `./bin/heyon explain --ownership --regions --warn-boxed app.hey` prints plain-English escape reasons, scalar replacement, region spans, and boxed fallbacks straight from the verified MIR artifact.
- `./bin/heyon build --phase-profile build/profile.json app.hey -o build/app` writes per-phase compile timings to JSON.
- `./bin/heyon build --dev --tier0 app.hey -o build/app` uses Heyon's pure-Heyon Tier-0 Mach-O/ELF codegen for quick edit-compile-run loops.

## Exact compiler nodes and deterministic identity

Syntax nodes carry exact byte spans, and resolved declarations carry numeric `(unit_id, node_id)` identities preserved across HIR, MIR-SSA, `heyon fix rename`, `heyon lsp`, and `define linkonce_odr` LLVM workers. Compiler nodes are generated from `compiler/schema/` with fixed slots, validators, and scoped zero-copy borrow readers (`with_<field>`). Incremental `.heymod` and source-index caches are isolated by stdlib root so different checkouts never pollute one another.

## Standard library vs OS PAL intrinsics

Before adding any runtime C entrypoint, check whether the feature belongs in pure Heyon (`stdlib/*.hey`). Codecs (`Deflate`, `Zlib`, `Gzip`, `Xz`, `Zstd`, `Tar`), arbitrary-precision math (`BigInt`), package management (`Packages`), `Json`, `Path`, `Text`, `Http` (including RFC 9112 parser helpers), `Web`, `Jobs`, and `JobsCluster` all live in `stdlib/*.hey` and compile straight through MIR-SSA.

Only low-level OS syscalls, scheduler primitives, and slab/region allocators enter the C Operating System Platform Abstraction Layer (`PAL`):

1. Declare the narrow C helper and its borrow/purity schema in `compiler/schema/` plus its internal-only `extern fn` in `stdlib/runtime_bindings/HeyPrelude.hey` (user code cannot declare `extern fn`).
2. Regenerate the checked-in `.hey` projections (`O(log N)` indexed `HeyRuntimeCallables.hey` and `HeyReceiverProtocols.hey`, `HeyModuleExposures.hey`, `hey_abi_id.h`) and advance the `HeyMirC.hey` bootstrap `seed/` only when the bootstrap compiler itself calls the new PAL symbol, verifying the `stage2 == stage3` fixed point.

See [Under the hood: every compiler & runtime concept](../UNDER-THE-HOOD-COMPILER-CONCEPTS.md), [Runtime boundary](../humans/runtime-boundary.md), and [Compiler pipeline](../humans/compiler-pipeline.md).
