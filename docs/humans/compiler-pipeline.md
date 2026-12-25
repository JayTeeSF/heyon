# Compiler pipeline

Heyon runs one pure-Heyon compiler driver (`heyon build-self`), one frontend (`.hey` and `.heyx`), one Static Single Assignment (`MIR-SSA`) middle-end, and zero C syntax-tree interpreter across `heyon`, `heyon -i`, `heyon build`, `heyon test`, `heyon check`, `heyon fix`, `heyon explain`, and `heyon lsp`.

```text
Heyon source (user .hey / .heyx modules + pure-Heyon stdlib/*.hey)
        |
        v
1. HEYX, TOKENIZER & LOSSLESS SYNTAX (HeyXFrontend -> HeyTokens -> HeySyntaxTree)
   1:1 .heyx spans + content cache; exact byte spans; operator-table precedence
        |
        v
2. CORE AST & NUMERIC RESOLUTION (HeyFinalSyntaxNodes + HeyNames + HeyProgramResolution)
   67-kind Core AST; lexical (unit_id, node_id) identities; stdlib-isolated .heymod cache; destructuring & warnings
        |
        v
3. TYPED TREE HIR (HeyHir + HeyHirInference)
   monotone worklist inference; Layer 1 call-instance tuples (@t<u>.<fn>#<Types>); Result<T>
        |
        v
4–7. SEALED-BLOCK MIR-SSA (HeyMirLowering -> HeyMirSsa -> HeyMirFacts -> HeyMirPhysical -> HeyMirLiveness -> HeyMirOwnership)
   - Braun sealed-block SSA over closed integer HeyIr opcodes (OP_* / TERM_*; zero op.kind string dispatch)
   - O(log N) binary-searched integer-indexed HeyRuntimeCallables / HeyReceiverProtocols tables
   - Exact [lo..hi] i64 & cyclic IntArray interval proofs, 63-bit LSB InlineInt, pure-Heyon BigInt overflow
   - Native i64 bitwise (& | ^ << >>), direct LLVM Bits.*64 intrinsics (@llvm.cttz/ctlz/ctpop/bswap.i64, 0 lines of C), inline Binary.read_u64/u32, 64-bit >4 GiB Bytes
   - Loop-invariant {data_ptr, len} hoisting (LICM), bounds-check elimination (BCE), SIMD reductions, musttail
   - Tuple/scalar replacement (SROA), compiler-fused single-probe OP_MAP_UPSERT, flat Array / contiguous AoS HEY_ARRAY_REPR_RECORD push+scan fusion / inline small-object slots
   - Closed-MIR interprocedural unboxed multi-return Result ABI (HeyMirResultAbi -> __mret register pairs { i1, i64/double/ptr/[2 x i64] })
   - Owner-scoped zero-RC borrows, zero-copy actor last-use moves, Perceus reuse, lexical scope arenas
        |
        v
8. INDEPENDENT MIR VERIFIER (HeyMirVerify)
   SSA, borrow, credit, region, and L-ACT-37 blocking-call invariants verified before emission
   (inspected directly by `heyon explain --ownership --regions --warn-boxed`)
        |
        +---> HeyMirLlvm: LLVM SSA (!alias.scope/!noalias, !prof, !llvm.loop, alwaysinline, musttail) + cached ThinLTO OS PAL (libhey_rt_thinlto.a) + hermetic llc/lld
        |       -> standalone binaries (heyon build), 2–3 ms cached script runs (heyon), heyon test,
        |          and compiled REPL prompt entries (heyon / heyon -i via tools/hey_repl.hey + Native.open)
        |
        +---> Pure-Heyon Tier-0 Mach-O/ELF dev codegen (heyon build --dev --tier0)
        |
        +---> HeyMirC: zero-bridge C bootstrap seed (seed/, bootstrap only; stage2 == stage3)
```

## Sources of truth

`compiler/schema/` holds the machine-consumed normative schemas:

- compiler node shapes and physical slots;
- closed operator registry (precedence, associativity, lowering contract);
- module exposure model;
- thin OS Platform Abstraction Layer (`PAL`) intrinsic signatures and borrow/purity effects.

Generators emit checked-in `.hey` projections consumed by ordinary builds, and verification gates regenerate and diff them so schema drift fails immediately without creating a bootstrap cycle.

## Forbidden duplication

- The tokenizer never decides prefix versus infix `-`.
- The parser never invents precedence outside the operator schema.
- The resolver never alters precedence or associativity, and compiler passes never guess types from identifier spelling.
- HIR and MIR pass structured Heyon graphs with closed integer `HeyIr` opcodes and `O(log N)` indexed callable/protocol tables—never raw expression strings, `op.kind` string dispatch, `STRING_TABLE_LOOKUP` text blobs, or text-IR sidecars.
- LLVM never invents language arithmetic; overflow and shift semantics are explicit in MIR-SSA.
- Interactive `heyon` compiles prompt entries through the exact same pipeline; there is no C interpreter twin.

## Exact compiler nodes

Compiler nodes are schema-generated values with fixed physical slots, typed constructors, child walkers, validators, and scoped zero-copy borrow readers (`with_<field>`). Escaping values use explicit owned readers so borrow handles cannot outlive their synchronous consumer.

## Authority invariants

- Scripts (`heyon FILE.hey`), binaries (`heyon build`), specs (`heyon test`), interactive `heyon` / `heyon -i` sessions, and the self-hosted compiler (`stage2 == stage3`) execute through the same eight-stage pipeline.
- CLI, web, iOS, Android, and Apple TV target profiles consume the same admitted HIR and verified MIR-SSA graphs.
- Release availability and platform qualification live in [Implementation status](../developers/implementation-status.md).
- For a plain-English visual walkthrough of every compiler and runtime concept in this pipeline, see [Under the hood: every compiler & runtime concept](../UNDER-THE-HOOD-COMPILER-CONCEPTS.md).
