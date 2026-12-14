# Compiler phases

JAyoTee compiles every `.jyt` and `.jytx` program, standard library module, spec, LSP query, and interactive `jayotee` prompt entry through one eight-stage pipeline driven by JAyoTee's pure-JAyoTee compiler driver (`jayotee build-self`, `tools/jyt_selfc_pipeline.jyt`):

```text
source files (.jyt / .jytx) + import graph
  -> 1. JytXFrontend (1:1 spans + content cache) -> JytTokens + lossless JytSyntaxTree
  -> 2. 67-kind Core AST + numeric (unit_id, node_id) resolution (JytProgramResolution, stdlib-isolated .jytmod cache)
  -> 3. Typed Tree HIR + #TypeTuple call-instance typing (JytHir + JytHirInference)
  -> 4. Braun sealed-block MIR-SSA (closed integer JytIr opcodes) + interval/guard/escape facts (JytMirSsa + JytMirFacts)
  -> 5–6. Layer 2 carrier/borrow workers, tuple/scalar replacement (SROA), fused single-probe Map upsert, musttail, SIMD reductions (JytMirPhysical)
  -> 7. Zero-RC borrows, zero-copy actor last-use moves, Perceus reuse, lexical scope arenas (JytMirLiveness + JytMirOwnership)
  -> 8. Independent verifier (JytMirVerify: SSA, RC, regions, L-ACT-37 blocking check)
        -> JytMirLlvm + cached ThinLTO OS PAL (pal.bc) + hermetic llc/lld
        -> or pure-JAyoTee Tier-0 Mach-O/ELF dev codegen (--dev --tier0)
```

`JytProgramResolution` admits source through `JytSyntaxTree` (integer parser frames) and `JytHirStatements` (integer statement plans), retaining Core AST nodes and numeric resolution facts in one admitted snapshot. Legacy statement-tree `.ast`/`.syntax` sidecars, text-IR scanners, `STRING_TABLE_LOOKUP` blobs, and the C syntax-tree interpreter are retired.

## Stage ownership

| Stage | Decides | Must not decide |
|---|---|---|
| Operator schema | spelling, forms, precedence, associativity, overridability, lowering contract | runtime control flow for a particular program |
| `.jytx` & Tokenizer (`JytXFrontend`, `JytTokens`) | template lowering with 1:1 spans, token boundaries, and longest match | prefix versus infix meaning |
| Parser & Core AST (`JytSyntaxTree`, `JytFinalSyntaxNodes`) | grammar form, precedence, associativity, destructuring, post-parse `elsif` / `case` desugaring | which imported declaration a name denotes |
| Resolver (`JytNames`, `JytProgramResolution`) | numeric `(unit_id, node_id)` bindings, module surfaces, receiver/operator binding, warnings | precedence or associativity |
| Typed Tree HIR (`JytHir`, `JytHirInference`) | monotone flow inference, `#TypeTuple` call-instance typing, `Result<T>` payloads | raw source text parsing or identifier-spelling heuristics |
| MIR-SSA & Lifetimes (`JytMirSsa`..`JytMirOwnership`) | closed integer `JytIr` opcodes, `O(log N)` callable/protocol tables, range & cyclic `IntArray` bounds, `InlineInt`, SROA, fused `Map` upsert, zero-copy actor last-use moves, Perceus reuse, regions | different arithmetic semantics from HIR |
| Verifier & Backends (`JytMirVerify`, `JytMirLlvm`, Tier-0) | independent SSA/RC/borrow/region check + `L-ACT-37` blocking check; `--warn-boxed` and `[secret_equality]` warnings; LLVM `.ll`/`.bc` + hermetic `llc`/`lld` or fast `--dev --tier0` native objects | reinterpreting source or inventing semantics |

## Inspect admission, timings, and ownership

```sh
./bin/jayotee phase admit app.jyt -o build/app.admitted.json
./bin/jayotee phase hir build/app.admitted.json -o build/app.hir
./bin/jayotee phase mir build/app.hir -o build/app.mir
./bin/jayotee phase llvm build/app.mir -o build/app.ll
./bin/jayotee phase build build/app.mir -o build/app
./bin/jayotee phase run build/app.mir -- argument
```

Each phase consumes the previous phase's artifact. `admit` writes the `hey-admitted-program` v6 record: the admitted dependency graph, every unit's held bytes and digest, the resolution, and the producer (JAyoTee release and syntax/resolver schemas). `hir` lowers that record and writes a `hey-hir-artifact` v1; `mir` lowers that to a verified `hey-mir-artifact` v1; `llvm`, `build`, and `run` verify and lower that MIR artifact. Each phase checks its input's format, version, producer, and source identity before running and reads no source, so an edit after `admit` does not change the later artifacts.

For day-to-day performance and ownership inspection without dumping raw MIR:

- `./bin/jayotee explain --ownership --regions --warn-boxed app.jyt` prints plain-English escape reasons, scalar replacement, region spans, and boxed fallbacks straight from the verified MIR artifact.
- `./bin/jayotee build --phase-profile build/profile.json app.jyt -o build/app` writes per-phase compile timings to JSON.
- `./bin/jayotee build --dev --tier0 app.jyt -o build/app` uses JAyoTee's pure-JAyoTee Tier-0 Mach-O/ELF codegen for quick edit-compile-run loops.

## Exact compiler nodes and deterministic identity

Syntax nodes carry exact byte spans, and resolved declarations carry numeric `(unit_id, node_id)` identities preserved across HIR, MIR-SSA, `jayotee fix rename`, `jayotee lsp`, and `define linkonce_odr` LLVM workers. Compiler nodes are generated from `compiler/schema/` with fixed slots, validators, and scoped zero-copy borrow readers (`with_<field>`). Incremental `.jytmod` and source-index caches are isolated by stdlib root so different checkouts never pollute one another.

## Standard library vs OS PAL intrinsics

Before adding any runtime C entrypoint, check whether the feature belongs in pure JAyoTee (`stdlib/*.jyt`). Codecs (`Deflate`, `Zlib`, `Gzip`, `Xz`, `Zstd`, `Tar`), arbitrary-precision math (`BigInt`), package management (`Packages`), `Json`, `Path`, `Text`, `Http` (including RFC 9112 parser helpers), `Web`, `Jobs`, and `JobsCluster` all live in `stdlib/*.jyt` and compile straight through MIR-SSA.

Only low-level OS syscalls, scheduler primitives, and slab/region allocators enter the C Operating System Platform Abstraction Layer (`PAL`):

1. Declare the narrow C helper and its borrow/purity schema in `compiler/schema/` plus its internal-only `extern fn` in `stdlib/runtime_bindings/JytPrelude.jyt` (user code cannot declare `extern fn`).
2. Regenerate the checked-in `.jyt` projections (`O(log N)` indexed `JytRuntimeCallables.jyt` and `JytReceiverProtocols.jyt`, `JytModuleExposures.jyt`, `jyt_abi_id.h`) and advance the `JytMirC.jyt` bootstrap `seed/` only when the bootstrap compiler itself calls the new PAL symbol, verifying the `stage2 == stage3` fixed point.

See [Under the hood: every compiler & runtime concept](../UNDER-THE-HOOD-COMPILER-CONCEPTS.md), [Runtime boundary](../humans/runtime-boundary.md), and [Compiler pipeline](../humans/compiler-pipeline.md).
