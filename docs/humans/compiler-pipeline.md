# Compiler pipeline

Jayotee runs one pure-Jayotee compiler driver (`jayotee build-self`), one frontend (`.jyt` and `.jytx`), one Static Single Assignment (`MIR-SSA`) middle-end, and zero C syntax-tree interpreter across `jayotee`, `jayotee -i`, `jayotee build`, `jayotee test`, `jayotee check`, `jayotee fix`, `jayotee explain`, and `jayotee lsp`.

```text
Jayotee source (user .jyt / .jytx modules + pure-Jayotee stdlib/*.jyt)
        |
        v
1. HEYX, TOKENIZER & LOSSLESS SYNTAX (HeyXFrontend -> HeyTokens -> HeySyntaxTree)
   1:1 .jytx spans + content cache; exact byte spans; operator-table precedence
        |
        v
2. CORE AST & NUMERIC RESOLUTION (HeyFinalSyntaxNodes + HeyNames + HeyProgramResolution)
   67-kind Core AST; lexical (unit_id, node_id) identities; stdlib-isolated .jytmod cache; destructuring & warnings
        |
        v
3. TYPED TREE HIR (HeyHir + HeyHirInference)
   monotone worklist inference; Layer 1 call-instance tuples (@t<u>.<fn>#<Types>); Result<T>
        |
        v
4–7. SEALED-BLOCK MIR-SSA (HeyMirLowering -> HeyMirSsa -> HeyMirFacts -> HeyMirPhysical -> HeyMirLiveness -> HeyMirOwnership)
   - Braun sealed-block SSA over closed integer HeyIr opcodes (OP_* / TERM_*; zero op.kind string dispatch)
   - O(log N) binary-searched integer-indexed HeyRuntimeCallables / HeyReceiverProtocols tables
   - Exact [lo..hi] i64 & cyclic IntArray interval proofs, 63-bit LSB InlineInt, pure-Jayotee BigInt overflow
   - Native i64 bitwise (& | ^ << >>), Bits.*64 intrinsics, inline Binary.read_u64/u32, 64-bit >4 GiB Bytes
   - Loop-invariant {data_ptr, len} hoisting (LICM), bounds-check elimination (BCE), SIMD reductions, musttail
   - Tuple/scalar replacement (SROA), compiler-fused single-probe OP_MAP_UPSERT, flat Array / inline small-object slots
   - Owner-scoped zero-RC borrows, zero-copy actor last-use moves, Perceus reuse, lexical scope arenas
        |
        v
8. INDEPENDENT MIR VERIFIER (HeyMirVerify)
   SSA, borrow, credit, region, and L-ACT-37 blocking-call invariants verified before emission
   (inspected directly by `jayotee explain --ownership --regions --warn-boxed`)
        |
        +---> HeyMirLlvm: LLVM SSA (!range, !tbaa, alwaysinline) + cached ThinLTO OS PAL (pal.bc) + hermetic llc/lld
        |       -> standalone binaries (jayotee build), 2–3 ms cached script runs (hey), jayotee test,
        |          and compiled REPL prompt entries (jayotee / jayotee -i via tools/hey_repl.hey + Native.open)
        |
        +---> Pure-Jayotee Tier-0 Mach-O/ELF dev codegen (jayotee build --dev --tier0)
        |
        +---> HeyMirC: zero-bridge C bootstrap seed (seed/, bootstrap only; stage2 == stage3)
```

## Sources of truth

`compiler/schema/` holds the machine-consumed normative schemas:

- compiler node shapes and physical slots;
- closed operator registry (precedence, associativity, lowering contract);
- module exposure model;
- thin OS Platform Abstraction Layer (`PAL`) intrinsic signatures and borrow/purity effects.

Generators emit checked-in `.jyt` projections consumed by ordinary builds, and verification gates regenerate and diff them so schema drift fails immediately without creating a bootstrap cycle.

## Forbidden duplication

- The tokenizer never decides prefix versus infix `-`.
- The parser never invents precedence outside the operator schema.
- The resolver never alters precedence or associativity, and compiler passes never guess types from identifier spelling.
- HIR and MIR pass structured Jayotee graphs with closed integer `HeyIr` opcodes and `O(log N)` indexed callable/protocol tables—never raw expression strings, `op.kind` string dispatch, `STRING_TABLE_LOOKUP` text blobs, or text-IR sidecars.
- LLVM never invents language arithmetic; overflow and shift semantics are explicit in MIR-SSA.
- Interactive `jayotee` compiles prompt entries through the exact same pipeline; there is no C interpreter twin.

## Exact compiler nodes

Compiler nodes are schema-generated values with fixed physical slots, typed constructors, child walkers, validators, and scoped zero-copy borrow readers (`with_<field>`). Escaping values use explicit owned readers so borrow handles cannot outlive their synchronous consumer.

## Authority invariants

- Scripts (`jayotee FILE.jyt`), binaries (`jayotee build`), specs (`jayotee test`), interactive `jayotee` / `jayotee -i` sessions, and the self-hosted compiler (`stage2 == stage3`) execute through the same eight-stage pipeline.
- CLI, web, iOS, Android, and Apple TV target profiles consume the same admitted HIR and verified MIR-SSA graphs.
- Release availability and platform qualification live in [Implementation status](../developers/implementation-status.md).
