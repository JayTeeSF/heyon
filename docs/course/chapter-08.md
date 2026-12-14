# Chapter 8 — MIR: The ABI Boundary

MIR is the middle of the pipeline and the hinge of JAyoTee's whole
architecture. It is short — this chapter mostly reads one real file —
but the *idea* it embodies (a stable, typed, textual contract in the
middle of a compiler) is the single most transferable lesson in this
book.

## From HIR to MIR

**Lowering** (Chapter 2) translates HIR's language-level view into
machine-level commitments. Concretely, JAyoTee's lowering maps every
language type onto its **ABI type** — the representation the runtime
and back end agree on:

| HIR (language) type | MIR (ABI) type | Meaning |
|---|---|---|
| `Int` | `i64` | 64-bit machine integer |
| `Bool` | `bool` | integer 0/1 |
| `String` | `str` | pointer to immutable string data |
| anything boxed | `boxed` | pointer to a runtime-managed box |

Recall the scalar/boxed split from Chapter 4 — MIR is where it becomes
explicit and permanent: every binding, parameter, and return in MIR
carries one of these four markers.

## Reading real MIR

The complete checked-in MIR for hello-world, golden file
`specs/mir/001_hello.mir`:

```
hey-mir 0.1
language 0.99.382a
unit application
source specs/conformance/core/001_hello.jyt
source-sha256 925644ace5d10a9c040b72db5a5f89f251b724eafdff3d094887f27aabd64231
hir-sha256 8af71759fd3149a2d1145112886d45a0faa596c22788bed362c98bde938a660d
abi hey-runtime-abi-v1
producer hey
schema hey-mir-core-v2
bindings hey-binding-v1
entry main() -> i32
  block entry
  say str "Hello, world"
  end
```

Compare it with the HIR from Chapter 7 — the differences *are* the
lowering:

- A new `hir-sha256` line: MIR records the content hash of the HIR it
  came from, chaining the provenance (source → HIR → MIR, each step
  fingerprinted).
- A new `abi hey-runtime-abi-v1` line: this file promises to be
  meaningful under version 1 of the runtime contract — the **ABI
  boundary** made literal.
- `entry main() -> Int` became `entry main() -> i32`: the language's
  `Int` answer gives way to the operating system's convention that a
  process exit status is a 32-bit integer.
- `say String` became `say str`; the body now opens with
  `block entry`, naming the entry **basic block** — a straight-line
  run of operations with one entry point, the unit the back end
  thinks in.

Larger programs add records you can now mostly predict: numbered
typed locals (`local b1 n:i64 = ...` — `b1` is a **binding id**, a
stable name the compiler uses regardless of source-level shadowing),
control operations for `if`/`while`, `fn` records with typed
signatures, and `actor`/`worker` records carrying Chapter 5's
structures down to the runtime.

## Why the boundary earns its keep

Everything above MIR (parser, semantics, HIR) can be reorganized
freely; everything below it (LLVM emission, the runtime) can trust the
format — the `abi` line is versioned, and changing it is a project
event, not a refactor. The gains:

- **Testability.** Specs pin exact MIR for given source
  (`specs/mir/*.mir` are goldens). A front-end change that alters
  lowering is caught byte-for-byte.
- **Auditability.** Chapter 12's trust argument depends on being able
  to *inspect* each translation step; textual MIR makes the middle of
  the compiler a document, not a memory dump.
- **Independence.** The back end (next chapter) needs no knowledge of
  JAyoTee syntax at all — its entire input world is this small format.

## Where it lives: `stdlib/JytMir.jyt`

At ~650 lines, lowering is the smallest stage — by design: most
intelligence sits in HIR typing before it and LLVM emission after it.

```jayotee
module JytMir
  fn lower_module_configured(hir_module: boxed, configuration: boxed) -> boxed  # typed HIR -> typed MIR
  fn lower_physical_module(module_value: boxed) -> boxed                        # typed MIR -> physical MIR
  fn verify_physical_module(module_value: boxed) -> boxed
  fn lower_file_to_path(hir_path: str, mir_path: str) -> bool
  fn validate_text(value: str) -> boxed     # check MIR well-formedness
  fn validate_file(path: str) -> boxed
end
```

| Internal function | Role |
|---|---|
| `hey_mir_abi_type(value: str) -> str` (l. 21) | the type table above |
| `hey_mir_operation_valid?(line: str) -> bool` (l. 451) | per-record validation |

Note that `validate_text` exists here (and in `JytHir`): each stage
can *check* its own format independently of producing it. The pipeline
driver validates at every hand-off, so a malformed intermediate fails
loudly at the boundary it crossed, not three stages later.

## Discussion questions

1. The exit-status type changes from `Int` (HIR) to `i32` (MIR). Why
   is this precisely a *lowering* decision and not a parsing or
   emission decision?
2. MIR chains hashes: `source-sha256` and `hir-sha256`. Design the
   staleness check for a three-stage build cache using these fields —
   what exactly do you compare, and when can you skip work?
3. Suppose JAyoTee wanted to add a `Float` scalar. List every place this
   chapter and Chapter 7 tell you must change, in order.
