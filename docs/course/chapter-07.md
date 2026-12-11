# Chapter 7 — Semantic Analysis and HIR

The parser guarantees *form*; this stage establishes *meaning*. Its
output is HIR — the first intermediate representation from Chapter 2 —
and by the end of this chapter you will read a real HIR file line by
line.

## What semantic analysis checks

Working over the parser's program graph, this stage answers questions
grammar cannot:

- **Name resolution.** Which definition does each name refer to? Do
  the modules you import exist? Are symbols used before any
  definition exists for them?
- **Builtin contracts.** Built-in operations have fixed shapes —
  calling `get(obj)` with one argument when it requires two is
  rejected here, with a source-anchored error.
- **Types.** Using the inference rules from Chapter 4 — literal
  shapes, operator evidence, and the builtin **signature table**
  (every builtin's parameter and return types) — every binding and
  expression is assigned a type: a scalar (`Int`, `Str`, `Bool`) or
  boxed.

## Reading real HIR

Here is the complete, checked-in HIR for the hello-world program —
the golden file `specs/hir/001_hello.hir`:

```
hey-hir 0.1
language 0.99.382a
unit application
source specs/conformance/core/001_hello.hey
source-sha256 925644ace5d10a9c040b72db5a5f89f251b724eafdff3d094887f27aabd64231
producer hey
schema hey-hir-core-v1
bindings hey-binding-v1
entry main() -> Int
  say String "Hello, world"
end
```

Read it top to bottom:

- `hey-hir 0.1` / `schema ...` — the format's name and version, so a
  consumer can refuse input it does not understand.
- `language 0.99.382a` — which language version produced it.
- `unit application` — this compiles to a runnable program (as opposed
  to a library unit).
- `source` / `source-sha256` — where it came from, and a **content
  hash**: a short fingerprint computed from the file's bytes, used to
  detect staleness (if the source changes, the hash changes) and to
  key caches. (`sha256` names the hash algorithm.)
- `entry main() -> Int` — the program block, as a function returning
  the process's exit status.
- `say String "Hello, world"` — the body: one print-line operation,
  annotated with the *language-level* type `String`.

Notice HIR is **textual**, like every Jayotee IR — printable, diffable,
and pinned by exact-output specs (this very file is one).

## Where it lives

Three cooperating modules:

**`stdlib/HeySemantics.hey`** (~240 lines) — program-level scanning
and import/symbol checks:

```jayotee
fn hey_semantics_scan_forms_value(source: str, text: str) -> boxed
fn hey_semantics_collect_symbols_value(forms: boxed) -> boxed
fn hey_semantics_check_imports_value(forms: boxed, errors: boxed) -> boxed

module HeySemantics
  fn analyze_text(source, text)
  fn analyze_file(path)
end
```

**`stdlib/HeySemanticBuiltins.hey`** (~340 lines) — the builtin
contract checker (string- and comment-aware, multi-line-call-aware):

```jayotee
fn hey_semantic_builtin_arg_count_scan(expr: str, start: i64, finish: i64) -> i64
fn hey_semantic_builtin_expr_error_scan(expr: str) -> str

module HeySemanticBuiltins
  fn validate_tree(tree: boxed) -> boxed
  fn validate_source(text: str) -> boxed
end
```

**`stdlib/HeyHir.hey`** (~2,000 lines) — typing and HIR emission. The
public API:

```jayotee
module HeyHir
  fn admitted_program(held: boxed, source: str, source_hash: str, graph_digest: str) -> boxed
  fn admitted_expression(node: boxed, frame: boxed) -> boxed
  fn emit_file_to_path(source: str, output: str, resolution: str) -> bool
  fn validate_module(module_value: boxed) -> boxed
  fn parse_text(value: str) -> boxed
  fn print(module_value: boxed) -> str
  fn validate_text(value: str) -> boxed
  fn validate_file(path: str) -> boxed
  fn semantic_type(value: str) -> str
end
```

`admitted_program` builds the typed HIR module from the admitted syntax
tree, and `admitted_expression` types one expression node inside a
frame of the bindings in scope. `print` and `parse_text` are the
round trip: `parse_text(print(m))` gives back the same module.

The **environment** (the frame) threaded through these calls is the
standard compiler-construction device: a map from names in scope to
what is known about them (here, their types), extended as bindings
are introduced.

## Discussion questions

1. HIR collects every function's signature *before* typing any
   body. What ordering problem does this two-pass design solve?
   Show a two-function program that breaks a single-pass design.
2. The HIR header carries `source-sha256`. Trace how a build system
   can use that hash to decide "nothing to do" without re-running the
   front end.
3. Why does the builtin arity checker need to be string- and
   comment-aware? Write a line of Jayotee that would fool a naive
   count-the-commas checker.
