# WP23 diagnostic corpus (qualification open)

Run `make stage-equivalence-diagnostic` with explicit native components and a
producer receipt. The gate requires its selected component binaries; it never
falls back to interpretation. The default resolver/pipeline/probe names are
product-named artifacts. An explicit bootstrap-native override remains component
evidence, not product qualification. `make stage-equivalence-harness-test` tests
orchestration invalidation and refusal behavior without compiling the compiler.

The toolchain role (named `heyc` in the receipt) is always `build/jyt-toolchain`; stage 0
(build/heyc) is deleted and never read. Required overrides for an explicit component run are
`PIPELINE`, `STAGE_PROBE`, `LLVM_INSTRUCTION_COUNT`, and `PRODUCER_RECEIPT`.
`OUT` retains all artifacts. `GROUP` selects one group. `JOBS=2` requires an
explicit executable `SLOT_RUNNER`; launch that controller outside a held slot.
The default sequential controller can itself run under one shared heavy slot.
Each unit has an independent namespaced compiler/cache directory. All compiler
sources must remain frozen until consumers exit.

The build receipt records `scope`, exact `tools` paths/SHA256 (heyc, pipeline, probe, llvm_count), and either conservative `sources` or separate
`compiler_producer_sources` and `probe_sources` maps. Every entry is checked
against this checkout before work. A separately rebuilt test probe can use a new
component receipt only after proving it is absent from the unchanged compiler
producer dependency closure; preserve the earlier receipt rather than rewriting
it. No admitted snapshot identity check is bypassed.

`tools/hey_stage_oracles.jyt` retains genuine syntax parse/AST print/source
reparse and independent LLVM-text checks. HIR/MIR validation uses the existing
pipeline commands directly. The pipeline publishes original admission with HIR;
ordered lowering and physical annotation consume one explicit constructor target
profile. LLVM consumes that independently validated physical module. Runtime
objects are built once from this checkout with matching compiler/profile flags.
Record inspection counts actual nested statements and preserves complete validated
artifacts byte for byte. A separate comparison-only view excludes only the two
source_identity locations, metadata.source_graph_identity, and origin.node_id plus
origin.span line/column positions on typed records. Unit/file references, literal
payloads, declarations, bindings, targets, ABI, operations and owners remain.
Each original source/admission is validated separately; coherent forged source
provenance must still refuse original annotation even when comparison views match.
This view is never compiler input or a rewritten artifact. Existing stale/missing
goldens remain failures; every cost comparison runs despite earlier oracle gaps.
`tools/llvm_stage_instruction_count.cpp` uses LLVM's reader, verifier and writer;
its static counts are diagnostic and never replace native retired instructions.

Producer phases cache successful artifacts by source/lookup inventory, exact
producer/source/schema/ABI/toolchain/flags and input dependency hashes. Each
output hash is checked on reuse. Failed producers are never cached. Oracle
changes rerun strict verification/comparison without compiling unchanged units.
Native outputs, allocation diagnostics and dynamic instruction samples are fresh
on every run. The closed repository lookup-domain inventory is conservative;
it includes source-path additions/removals. Loader-admitted parse edges remain
trusted: unit digests do not authenticate arbitrary parse-edge tampering or
lookups outside this declared repository domain.

The first missing/mismatched golden remains a named failure. Later successful
receipts are diagnostic only. Separately, `observed_pair_boundary` records the
first strict pair difference without hiding it behind incomplete oracle coverage.
No statement removal, alpha-renaming, allocation normalization or counter
substitution occurs. Darwin requires actual `/usr/bin/time -l` retired counts;
Linux requires system perf and reports unavailable counters as failures.

The small case HIR/MIR expectations predate the workload and intentionally remain
stale failing expectations, not automatically replaced emitter snapshots. Other
stage goldens are missing. The four other groups therefore remain unqualified even
where MIR and measured costs agree. The interpolation/concat pair has reviewed
raw HIR and exact-profile MIR/LLVM fixtures for the captured arm64 macOS profile,
with independent original-admission, native output and cost receipts. This does
not qualify other target profiles or Linux. Expected native checksums are independently
arithmetic-derived; see workload.md. Case/for/interpolation production MIR gaps
remain mandatory open work. This diagnostic target does not replace a mandatory
release qualification gate; release wiring must follow actual contract closure.

Golden manifest format2 keeps target-free HIR expectations shared. MIR/LLVM
expectations live only under `goldens.profiles[SHA256]`, where SHA256 identifies
the exact original constructor JSON bytes. Each entry names its pinned profile
file plus MIR and LLVM fixtures. The pinned profile bytes must equal the current
constructor bytes; there is no global or platform-name fallback. Another host,
including Linux, fails for a missing reviewed profile until that host provides
its own original admission, configured IR, native proof and reviewed fixtures.
Profile-keyed fixtures qualify only that exact profile, never the full platform
matrix. Missing/stale/legacy-format expectations remain explicit failures.
