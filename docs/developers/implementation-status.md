# Implementation status

The public manual describes the settled Jayotee language contract (currently `v0.99.617a`). This page shows what ships today and how release availability is tracked without weakening that contract.

## One compiler, every surface

One pure-Jayotee frontend and one MIR-SSA middle-end own tokenization, `.heyx` template lowering, Core AST desugaring, numeric name resolution, module surfaces, receiver calls, operator bindings, range/lifetime facts, and diagnostics across `hey`, `hey -i`, `hey build`, `hey test`, `hey check`, `hey explain`, `hey lsp`, `hey fix`, and self-hosted builds (`hey build-self`, `stage2 == stage3`).

Frontend authority requires:

1. tokenizer, Core AST, and resolved-name facts stay identical across native builds, `hey test`, interactive `hey` (`tools/hey_repl.hey`), `hey lsp`, and the `HeyMirC.hey` bootstrap seed (`seed/`);
2. generated compiler-node readers use scoped borrows with zero local snapshot clones while every escaping value remains explicitly owned;
3. CLI, web, iOS, Android, and Apple TV compile receipts exercise the same facts;
4. scaling evidence has no unresolved superlinear copy mechanism; and
5. there is no C interpreter or compatibility frontend fallback.

`docs/publication-status.tsv` is the publication-time availability record. A transition state adds one site-wide notice. A stable state removes that notice; language pages do not change.

## What ships today (`v0.99.617a`)

| Area | Status | Notes |
|---|---|---|
| Core language & `.heyx` | works today | Immutable bindings, array/record destructuring, strict `Int`/`Float` + `Int.parse`/`Float.parse`, out-of-bounds fail-fast, first-class `.heyx` with 1:1 source spans, 134 legacy bare builtins retired |
| Actors & execution budgets | works today | Zero-copy atomic-RC sends & last-use moves, 30 s default Web request budget, configurable actor turn timeouts, graceful-then-interrupt stop/cancel |
| Distributed `JobsCluster` | works today | Durable write-ahead log (`wal_path`), fail-closed `quorum_log` adapter, `partition_by` shard ordering, automatic `SIGTERM` drain |
| Security & secrets | works today | Constant-time `Secret.equal?`, `[secret_equality]` compiler warning, `tools/hey_secret_lint.hey` |
| Native extensions & TLS | works today | Static Native ABI v2, compile-time blocking check (`L-ACT-37`), Apple `Network.framework` TLS on macOS, runtime `dlopen` OpenSSL 3 on Linux, native Schannel TLS on Windows |
| Developer tooling | works today | `hey fix`, `hey fix rename`, `hey explain`, self-hosted `hey lsp`, `hey build --dev --tier0`, `--phase-profile`, pure-Jayotee driver (`hey build-self`), slim ~49 MB `llc`/`lld` codegen SDK |

## Settled source contract

- Modules end with explicit `exposes` declarations; facade modules may use `exposes *`.
- Bare imports provide qualified access. `as` renames a module, `exposing:` adopts selected names, `old as new` aliases a selector, `forms:` narrows supported forms, and `conceals:` removes adopted/default names.
- Imports never re-export implicitly, and runtime `Module.load(...)` never creates lexical names.
- Receiver calls resolve statically and insert the receiver as argument one.
- Callable-field versus imported-receiver conflicts follow lexical nearest/latest selection and produce a warning with both locations.
- The closed arithmetic, comparison, boolean, bitwise, range, spread, call/member, and state-update operator set has one parser-owned precedence table.
- Ordinary bindings stay immutable; `set` updates only actor, monitor, or supervisor state slots (and local loop accumulators).
- Tokenizer, parser, `.heyx`, and resolver diagnostics retain original source spans before HIR.

Reusable import surfaces are ordinary facade modules. A separate compile-time selector-manifest feature remains deliberately deferred until a concrete use cannot be served by a facade.

## One compiler path

```text
source (.hey / .heyx) and import graph
  -> tokens + lossless HeySyntaxTree (1:1 spans)
  -> 67-kind Core AST + numeric (unit_id, node_id) resolution
  -> Typed Tree HIR (#TypeTuple call-instance typing)
  -> Sealed-block MIR-SSA (closed integer HeyIr opcodes, O(log N) tables, SROA, fused Map upsert)
  -> HeyMirVerify (SSA, ownership, regions, L-ACT-37 blocking checks)
  -> HeyMirLlvm + cached ThinLTO OS PAL (pal.bc)  [or --dev --tier0 pure-Hey dev backend]
  -> native executable (via hermetic llc/lld)
```

No lower stage reopens raw source to rediscover precedence, receiver structure, import meaning, argument binding, or operator semantics.

## Evidence

Current measured evidence belongs in the repository gate ledger and release verification receipts. The standing architecture and compiler pipeline notes in [docs/humans/](../humans/README.md) remain normative.
