# Heyon Pure-Core Semantics Specification

> **Status:** Authoritative formal-verification baseline for Heyon's pure core
> **Pinned checkout:** Public Heyon `v0.1.14` (commit `3071f91`)
> **Audience:** Compiler engineers, formal-verification engineers, and language maintainers

If you are going to prove that Heyon's compiler preserves program meaning—from resolved HIR through MIR-SSA, ownership analysis, and LLVM lowering—you first need one unambiguous answer to a simple question: **what does a pure Heyon program actually mean?**

This specification defines the operational semantics of Heyon's **pure core**. Every settled rule cites the exact documentation (`docs/developers/...`, `docs/humans/...`), language or compiler spec (`specs/language/...`, `specs/compiler/...`), or generated compiler table (`compiler/generated/...`) in this repository that establishes it. Everything *not* yet pinned down—or where docs and specs disagree—is called out explicitly in [Section 10: Undefined / Under-Specified Cases](#10-undefined--under-specified-cases).

---

## The One Rule Before Everything Else: Verify Resolved HIR, Never Surface Text

Before diving into values and operators, lock in the architectural boundary of this semantics:

```text
  surface .hey source
         │
         ▼  (lexer + parser + operator registry)
     Core AST            ── surface spellings like `a ** b` or `x.tag()` are STILL AMBIGUOUS
         │
         ▼  (HeyNames + HeyProgramResolution + HeyHirInference)
    Resolved HIR         ◀── START FORMAL VERIFICATION HERE
         │                   every name, operator, and receiver call has a fixed
         │                   (unit_id, node_id) binding or closed semantic op ID
         ▼
   MIR-SSA -> LLVM
```

Because Heyon supports file-local `import ... exposing: ...`, `conceals:`, imported `:dotted` receiver forms, HIR type-directed receiver dispatch, and per-file overridable operators, **surface syntax does not have context-free semantics**. The semantic rules below define the meaning of **resolved HIR programs** (after name resolution, module exposure checking, receiver desugaring, operator binding, and `elsif`/`case` desugaring).

- Citations: `docs/developers/13-language-reference.md` (Compiler contract, lines 339–345), `docs/developers/compiler-phases.md` (lines 1–30), `docs/developers/modules-and-packages.md` (lines 1–4, 109–140), `specs/compiler/1274_resolved_symbol_identity_contract.hey`.

---

## 1. Scope of the Pure Core

Formal verification starts with a closed, deterministic, side-effect-free subset of Heyon. Concurrency, floating-point nuances, I/O, and FFI are deliberately layered on later once the pure core is proved sound.

### 1.1 Included in the Pure Core

| Feature | Pure-Core Surface | Primary Sources |
|---|---|---|
| **Scalar values** | `nil`, `Bool` (`true`, `false`), `Int` (exact arbitrary-precision integer), `String` (byte-length-tracked UTF-8/arbitrary-byte text) | `docs/developers/13-language-reference.md`, `docs/developers/01-language-guide.md`, `specs/language/010_values_and_expressions.hey`, `specs/language/1429_string_nul_stored_length.hey` |
| **Aggregate values** | Immutable `Array` (`[e1, ...e2]`), dynamic insertion-ordered `Record`/`Map` (`{k: v, [expr]: v, ...base}`), counted `Range` (`a ..< b`, `a .. b`) | `docs/developers/13-language-reference.md`, `specs/language/076_json_arrays.hey`, `specs/language/1146_object_insertion_order_representation.hey`, `specs/language/1470_v614a_closed_ranges.hey`, `specs/language/1472_v614a_computed_object_keys.hey` |
| **Callables** | Named `fn` declarations, anonymous `fn(...) ... end`, first-class function values, bound callables via `bind(f, arg...)`, required/optional/rest/named parameters | `docs/developers/functions-and-callables.md`, `specs/language/060_functions.hey`, `specs/language/950_callable_values_and_dispatch.hey`, `specs/language/952_bound_callable_closure.hey`, `specs/language/1475_v614a_ergonomics_operators_worker_sort_secret.hey`, `specs/language/function_params/010..190` |
| **Bindings & local accumulators** | Immutable `let` bindings, destructuring (`let [a, b]`, `let {x, y}`), local `set` rebinding of local accumulators/parameters with value semantics | `docs/developers/13-language-reference.md` (lines 52–71), `specs/language/020_set_and_control_flow.hey`, `specs/language/1201_param_rebind_value_semantics.hey`, `specs/language/1425_maps_keep_insertion_order.hey` |
| **Control flow** | `if` / `elsif` / `else`, `case` / `when` / `else`, `while`, `until`, `for ... in ...`, `return`, `fail` | `docs/developers/13-language-reference.md` (lines 170–215), `specs/language/055_fail_statement.hey`, `specs/language/1384_elsif.hey`, `specs/language/1385_case_when.hey`, `specs/language/683_typed_ir_until_loop_backend.hey` |
| **Operators** | Integer arithmetic (`+ - * / % **`, unary `-`), string concat/repeat/compare (`+`, `*`, `== != < <= > >=`), array concat (`+`), structural equality (`== !=`), boolean (`and or not && || !`), bitwise (`& \| ^ << >>`), ranges (`..< ..`), spread (`...`) | `docs/developers/operators-and-arithmetic.md`, `specs/language/1281_operator_operand_types_at_compile.hey`, `specs/language/1386_native_bitwise_swar_binary_u64.hey`, `specs/language/1446_nested_container_equality.hey` |
| **Pure built-in casts & helpers** | `Bool(x)` / `!!x`, `Int(x, base)` / `to_i`, `String(x)` / `to_s`, `type(x)`, `len(x)`, `get`, `put`, `push`, `del`/`delete`, `merge`, `keys`, `values`, `has?`, `bind`, `Text.byte_at`, `Text.starts_with_at?` | `docs/developers/13-language-reference.md` (lines 257–286), `specs/compiler/scalar_constructors_spec.hey`, `specs/language/1146_object_insertion_order_representation.hey`, `specs/language/1373_text_byte_reads.hey`, `specs/language/1435_builtins_every_arity.hey` |
| **Modules & static resolution** | `module`, `exposes` (`:qualified`, `:unqualified`, `:dotted`, `:property`, `:infix`, `within: :package`), `private`, `import` (`as`, `exposing:`, `forms:`, `conceals:`), `::Root` | `docs/developers/modules-and-packages.md`, `docs/developers/visibility-and-private-imports.md`, `specs/compiler/1272_module_exposure_boundary_contract.hey`, `specs/language/1476_v614a_module_imports_c1_c6.hey` |

### 1.2 Explicitly Excluded from the Pure Core

| Excluded Feature | Why Excluded from Pure Core | Reference |
|---|---|---|
| **`Float` (IEEE-754 decimals)** | Floating-point rounding, `-0.0`, `NaN`/`Inf` rejection, mixed `Int`/`Float` promotion (`1 == 1.0`), and float formatting require a separate IEEE-754 verification layer. | `docs/developers/13-language-reference.md` (line 304), `specs/language/1149_float_arithmetic_operator_matrix.hey`, `test/fixtures/conformance/arithmetic_ledger.tsv` |
| **`Bytes` & `Binary`** | Binary buffer views, zero-copy `mmap` slices, and endianness decoders belong to the systems/I/O layer. | `docs/developers/idiomatic-speed-and-warn-boxed.md` (section 4), `specs/language/110_bytes_strings.hey` |
| **Actors, mailboxes, supervision** | `actor`, `state`, `spawn`, `send`, `receive`, `join`, `stop`, `sleep`, `link`, `monitor`, `supervise` introduce concurrency, nondeterministic scheduling, and isolated mutable actor state. | `docs/developers/12-actors-and-mailboxes.md`, `docs/humans/design/43-plumbing-porcelain-data-model-rfc.md` |
| **Workers, `Jobs`, and `Streams`** | Parallel worker pools, bounded queues, retries, timeouts, durability, and distributed clusters depend on the runtime scheduler and OS threads. | `docs/developers/concurrency-and-jobs.md`, `docs/humans/design/43-plumbing-porcelain-data-model-rfc.md` |
| **FFI (`Native`, `extern fn`)** | Foreign C symbols escape Heyon's operational semantics; user code cannot declare `extern fn`. | `docs/developers/compiler-phases.md` (line 61), `docs/developers/native-extensions.md` |
| **`Eval` and `Module.load`** | Runtime code compilation and dynamic plugin loading violate the closed-world resolved-HIR boundary. | `docs/developers/eval.md`, `docs/developers/modules-and-packages.md` (lines 188–194) |
| **I/O & OS capabilities** | `says`, `print`, `warn`, `write`, `log`, `Files`, `Net`, `Process`, `Time`, `Env`, `Web`, `Crypto`, `exit` observe or mutate the external world. *(Note: pure-core specs use `says` only as a test-harness observer.)* | `docs/developers/13-language-reference.md` (line 77), `docs/developers/io.md`, `docs/humans/runtime-boundary.md` |
| **`Secret`, `Matrix`, `Tensor`** | Redacted secret wrappers and GPU/CPU numeric tensor kernels are specialized domain libraries. | `specs/language/1475_v614a_ergonomics_operators_worker_sort_secret.hey`, `specs/language/1528_matrix_explicit_gpu_precision_and_dispatch.hey` |

---

## 2. Value Domain, Equality, and Immutability

### 2.1 Semantic Value Domain

Every runtime value in the pure core belongs to the disjoint union `Val`:

```text
Val ::= Nil
      | Bool(b)                 where b ∈ {false, true}
      | Int(n)                  where n ∈ ℤ  (mathematical integers; see Section 3)
      | Str(bytes)              where bytes ∈ Seq(Byte), length stored explicitly
      | Arr(elems)              where elems ∈ Seq(Val)
      | Rec(entries)            where entries ∈ OrderedMap(Key, Val), Key ::= Str | Int
      | Range(lo, hi, excl)     where lo, hi ∈ ℤ, excl ∈ {false, true}
      | Callable(target, bound) where target is a resolved function identity, bound ∈ Seq(Val)
```

Key representation invariants established by the specs:

1. **Strings carry explicit byte length; NUL (`0x00`) is ordinary data.** Every string operation reads the stored byte length and never rescans for NUL terminators. `len(s)` counts stored bytes, and `Text.byte_at(s, i)` returns the unsigned byte (`0..255`) at byte offset `i`.
   - Citations: `specs/language/1429_string_nul_stored_length.hey`, `specs/language/1373_text_byte_reads.hey`.
2. **Arrays are finite, 0-indexed, heterogeneous value sequences.** The runtime may store homogeneous `Int` arrays in unboxed `int64_t[]` (`HEY_ARRAY_REPR_I64`) and transparently widen to boxed `HeyValue[]` when a `BigInt` or non-`Int` is inserted; this representation shift is completely invisible to pure-core semantics.
   - Citations: `docs/developers/idiomatic-speed-and-warn-boxed.md` (lines 41–50), `specs/language/1450_unboxed_homogeneous_arrays.hey`.
3. **Records/Maps are dynamic, insertion-ordered maps keyed ONLY by `Str` or `Int` (including `BigInt`).** `Str` and `Int` keys are strictly distinct (`'1'` and `1` are different keys). Using any other key type (e.g., `Float`, `Bool`, `Nil`, `Arr`) is an error.
   - Citations: `specs/language/1146_object_insertion_order_representation.hey`, `specs/language/1274_runtime_typed_subscript_key.hey`, `specs/language/1425_maps_keep_insertion_order.hey`, `specs/language/constructs/015_computed_key_must_be_string_or_int.hey`.
4. **Value graphs are strictly acyclic.** No array or record can ever contain itself directly or transitively; self-embedding (`set a = push(a, a)`) stores an independent value copy, never a cycle.
   - Citations: `specs/language/1200_value_graph_acyclicity_tripwire.hey`, `specs/language/1220_cow_uniqueness_barrier.hey` (lines 75–81).
5. **Ranges represent lazy integer sequences.** `lo ..< hi` is half-open (`[lo, hi)`), `lo .. hi` is closed (`[lo, hi]`). If `lo > hi` (or `lo >= hi` for half-open), the range is empty (`len == 0`). Closed ranges up to `INT64_MAX` iterate without wrapping.
   - Citations: `docs/developers/13-language-reference.md` (lines 310–315), `specs/language/1470_v614a_closed_ranges.hey`.
6. **Callables are immutable first-class values.** Named functions, module functions, anonymous `fn` values, and `bind(f, v1, ...)` closures have `type(f) == 'callable'` and may be passed as arguments or stored in arrays and records.
   - Citations: `docs/developers/functions-and-callables.md`, `specs/language/950_callable_values_and_dispatch.hey`, `specs/language/952_bound_callable_closure.hey`.

### 2.2 Structural Equality (`==` and `!=`)

`a != b` is always the exact boolean negation of `a == b`. In the pure core (where `Float` is excluded):

| Left | Right | `a == b` Rule | Citation |
|---|---|---|---|
| `Nil` | `Nil` | `true` | `specs/language/1366_nil_comparison_meaning.hey` |
| `Nil` | any non-`Nil` (including `''`, `'nil'`, `0`, `false`) | `false` (decided by runtime representation, never stringification) | `specs/language/1366_nil_comparison_meaning.hey` |
| `Bool(a)` | `Bool(b)` | `a ↔ b` | `specs/language/010_values_and_expressions.hey` |
| `Int(a)` | `Int(b)` | Mathematical equality `a = b` in $\mathbb{Z}$ (regardless of `i64`/`InlineInt`/`BigInt` representation) | `specs/language/1523_checked_i64_overflow_and_inline_smi.hey`, `specs/language/1547_v0112_smi_fast_path_and_bigint_overflow.hey` |
| `Str(a)` | `Str(b)` | Exact byte-sequence equality (including embedded NUL bytes) | `specs/language/1113_string_relational_llvm.hey`, `specs/language/1429_string_nul_stored_length.hey` |
| `Arr(a)` | `Arr(b)` | Structural, **order-sensitive**: same length and `a[i] == b[i]` for every `0 <= i < len` | `specs/language/1446_nested_container_equality.hey` |
| `Rec(a)` | `Rec(b)` | Structural, **key-order-independent**: exact same set of present keys (a missing key does NOT equal a key mapped to `nil`), and `a[k] == b[k]` for every key `k` | `specs/language/1446_nested_container_equality.hey` |
| Distinct pure-core kinds (e.g., `Int(1)` vs `Str('1')`, `Int(42)` vs `Str('true')`) | — | `false` | `specs/language/010_values_and_expressions.hey`, `specs/language/1447_nested_numeric_equality_matches_bare.hey` |

### 2.3 Immutability, Local `set`, and No Observable Aliasing

Heyon's pure core has **strict value semantics**: values are immutable, and there is **no observable aliasing** between any two bindings, parameters, array elements, or record fields.

```heyon
let original = {a: 1}
let updated  = put(original, 'b', 2)
# original is STILL {a: 1}; updated is {a: 1, b: 2}
```

How `let` and `set` work in the pure core:

- **`let x = expr`** binds a fresh immutable lexical variable `x` in the current block scope (`docs/developers/13-language-reference.md`, lines 54–60).
- **`set x = expr`** (and compound forms `set x += expr`, etc.) **rebinds a local variable slot or function parameter locally**—never mutating the value previously held by `x`, and never affecting the caller's argument or any other binding that held that value (`docs/developers/13-language-reference.md` line 60; `specs/language/020_set_and_control_flow.hey`; `specs/language/1201_param_rebind_value_semantics.hey`).
- **Indexed local update (`set m[k] = v`)** is value-semantic rebinding equivalent to `set m = put(m, k, v)`: any copy of `m` captured before the update remains unchanged (`specs/language/1425_maps_keep_insertion_order.hey`; `specs/language/1263_inplace_indexed_store_value_semantics.hey`).
- **Module constants (`let K = ...` inside a `module`) cannot be rebound:** `set K = ...` is a compile-time error (`specs/language/1476_v614a_module_imports_c1_c6.hey`, C1).
- **Copy-on-Write (COW) is an invisible optimization:** Under the hood, the runtime may mutate a container's buffer in place when `hey_rc_count_is_unique(refs)` proves `refcount == 1`, or unshare/clone before writing when `refcount > 1`. In pure-core semantics, every `put`, `push`, `del`, `merge`, and spread produces a mathematically fresh value with zero aliasing (`specs/language/1147_object_value_semantics_across_sizes.hey`, `specs/language/1220_cow_uniqueness_barrier.hey`, `specs/language/1450_unboxed_homogeneous_arrays.hey`).

> **Note on doc-vs-spec discrepancy:** `docs/developers/operators-and-arithmetic.md` (lines 151–172) and `docs/developers/01-language-guide.md` (lines 27–39) describe `set` as restricted exclusively to actor/monitor/supervisor `state` slots, whereas `docs/developers/13-language-reference.md` (line 60) explicitly allows local loop accumulators and specs `020`, `1201`, `1425`, and `1475` rely on local and parameter `set`. Formal verification of the v0.1.14 pure core MUST model local `set` as local-environment slot rebinding (SSA phi-node update) with strict value semantics; see [Section 10, Issue #7](#10-undefined--under-specified-cases).

---

## 3. Integer Semantics (Exact $\mathbb{Z}$ + The `i64` Boundary Leak)

### 3.1 The Three-Tier Implementation vs. The Mathematical Specification

Heyon's integers are designed so ordinary code runs in raw CPU registers while arithmetic never silently wraps around:

```text
  Tier 1 — Proven i64 (HeyMirFacts interval proof)
    [ signed 64-bit two's-complement register ]   ── 1-cycle add / sub / mul / bitwise

  Tier 2 — Unbounded 63-bit LSB InlineInt (SMI)
    bits 63..1: signed 63-bit payload [-2^62, 2^62 - 1]  |  bit 0 = 1  (zero heap alloc)
    bits 63..1: aligned HeyBigInt* heap pointer          |  bit 0 = 0  (heap BigInt)

  Tier 3 — Heap BigInt (arbitrary-precision limbs)
    exact signed integer in ℤ, promoted on overflow of Tier 2
```

- **Exact arbitrary-precision semantics:** Integer literals outside signed 64-bit range (`99999999999999999999`, `0xF_FFFF_FFFF_FFFF_FFFF`) and arithmetic results that overflow 63-bit `InlineInt` (`4611686018427387903 + 1`, `-(-4611686018427387904)`) or 64-bit signed integer bounds (`9223372036854775807 + 1`, `-9223372036854775808 - 1`, `INT64_MIN / -1 == +9223372036854775808`, `1 << 63`) **widen exactly in $\mathbb{Z}$** and NEVER wrap silently.
  - Citations: `docs/developers/13-language-reference.md` (lines 283–285, 305), `docs/developers/operators-and-arithmetic.md` (lines 76–84, 134), `docs/developers/idiomatic-speed-and-warn-boxed.md` (lines 11–24), `specs/language/1424_int_literal_beyond_int64_is_big.hey`, `specs/language/1523_checked_i64_overflow_and_inline_smi.hey`, `specs/language/1547_v0112_smi_fast_path_and_bigint_overflow.hey`, `specs/language/1386_native_bitwise_swar_binary_u64.hey`, `test/regression_int_min_div_mod_overflow.sh`.

### 3.2 Modeling the Native `i64` Slot Leak Explicitly (`Abort(i64_boundary)`)

There is **one documented representation boundary** where Heyon's `i64` machine tier is observable in language semantics:

> *"Oversized integer text widens to an exact arbitrary-precision `Int` rather than saturating or wrapping, and **fails fast with a 64-bit boundary error when a native `i64` slot is required**."*
> — `docs/developers/13-language-reference.md`, lines 283–285.

For formal verification, **we MUST NOT pretend integers are unconditionally $\mathbb{Z}$ at every boundary**. Doing so would make the model unsound whenever a compiler lowering or runtime primitive narrows an `Int(n)` into a required native `i64` slot. Instead, we define an explicit narrowing guard primitive `require_i64(n)`:

```text
require_i64(Int(n)) =
  if -2^63 <= n <= 2^63 - 1  then  Ok(i64(n))
                             else  Abort(i64_boundary, "64-bit boundary error")
```

This keeps the formal model both **simple** (pure arithmetic operates directly in $\mathbb{Z}$) and **sound** (any operation whose contract requires a native `i64` slot invokes `require_i64`, turning out-of-range values into a defined fail-fast abort instead of silent truncation or wraparound). *(Note: Which exact pure-core primitives require `require_i64` is still under-specified in the current specs; see [Section 10, Issue #1](#10-undefined--under-specified-cases).)*

### 3.3 Integer Operator Semantics

For `a, b ∈ ℤ` (operating on resolved built-in integer operations):

| Operator | Mathematical Semantics | Defined Abort Conditions | Citations |
|---|---|---|---|
| `a + b` | `Int(a + b)` in $\mathbb{Z}$ | None | `docs/developers/operators-and-arithmetic.md` (lines 76–84), `specs/language/1424_int_literal_beyond_int64_is_big.hey`, `specs/language/1523_checked_i64_overflow_and_inline_smi.hey` |
| `a - b` | `Int(a - b)` in $\mathbb{Z}$ | None | `specs/language/1424_int_literal_beyond_int64_is_big.hey`, `specs/language/1523_checked_i64_overflow_and_inline_smi.hey` |
| `-a` (prefix) | `Int(-a)` in $\mathbb{Z}$ (including `-(-2^62)` and `-(-2^63)`) | None | `specs/language/1523_checked_i64_overflow_and_inline_smi.hey`, `specs/language/1547_v0112_smi_fast_path_and_bigint_overflow.hey` |
| `a * b` | `Int(a * b)` in $\mathbb{Z}$ | None | `specs/language/1523_checked_i64_overflow_and_inline_smi.hey`, `specs/language/1547_v0112_smi_fast_path_and_bigint_overflow.hey` |
| `a / b` | **Truncating integer quotient toward zero**: `trunc(a / b)` in $\mathbb{Z}$ (e.g. `-7 / 2 = -3`, `7 / -2 = -3`, `INT64_MIN / -1 = +9223372036854775808`) | `b == 0` -> `Abort(arithmetic, "/ by zero")` | `docs/developers/13-language-reference.md` (lines 302–303), `docs/developers/operators-and-arithmetic.md` (lines 68–74), `specs/language/1318_integer_division_by_zero_fails_closed.hey`, `test/fixtures/conformance/arith_lane_convergence_core.hey`, `test/regression_int_min_div_mod_overflow.sh` |
| `a % b` | **Truncating remainder** matching `/` (`a == (a / b) * b + (a % b)`, sign of dividend: `(-7) % 3 = -1`, `7 % (-3) = 1`, `(-17) % 5 = -2`, `17 % (-5) = 2`, `INT64_MIN % -1 = 0`) | `b == 0` -> `Abort(arithmetic, "% by zero")` | `specs/language/1318_integer_division_by_zero_fails_closed.hey`, `specs/language/1547_v0112_smi_fast_path_and_bigint_overflow.hey`, `test/fixtures/conformance/arith_lane_convergence_core.hey`, `test/fixtures/conformance/arithmetic_ledger.tsv` (lines 119–130), `test/regression_int_min_div_mod_overflow.sh` |
| `a ** b` | For `b >= 0`, exact `Int(a^b)` in $\mathbb{Z}$ *(negative `b` may yield `Float`, leaving the pure core; see Section 10 #10)* | Negative/complex domain errors when non-real | `docs/developers/operators-and-arithmetic.md` (lines 85–93) |
| `< <= > >=` | Total order on $\mathbb{Z}$ | None | `specs/language/1424_int_literal_beyond_int64_is_big.hey`, `specs/language/1523_checked_i64_overflow_and_inline_smi.hey`, `specs/language/1547_v0112_smi_fast_path_and_bigint_overflow.hey` |
| `& \| ^` | Infinite two's-complement bitwise AND, OR, XOR (e.g., `-1 & 255 = 255`, `-1 ^ 255 = -256`) | Non-integer operand -> error | `docs/developers/13-language-reference.md` (line 308), `docs/developers/operators-and-arithmetic.md` (lines 121–137), `specs/language/1386_native_bitwise_swar_binary_u64.hey` |
| `a << k` | Left shift `a * 2^k` in $\mathbb{Z}$; promotes cleanly to `BigInt` past 63 signed bits (`1 << 63 = 9223372036854775808`) | `k < 0` -> `Abort` (exit 70) | `docs/developers/operators-and-arithmetic.md` (lines 133–134), `specs/language/1386_native_bitwise_swar_binary_u64.hey` |
| `a >> k` | Arithmetic floor right shift `floor(a / 2^k)` (e.g., `-8 >> 1 = -4`, `-9 >> 1 = -5`; on a 64-bit value, `k >= 63` yields `0` for `a >= 0` and `-1` for `a < 0`) | `k < 0` -> `Abort` (exit 70) | `docs/developers/operators-and-arithmetic.md` (lines 133–134), `specs/language/1386_native_bitwise_swar_binary_u64.hey` |

### 3.4 Strict Integer Conversions (`Int(v, base)` / `to_i(v, base)`)

- `Int(v)` and `to_i(v)` are aliases (`docs/developers/13-language-reference.md`, lines 264–285; `specs/compiler/scalar_constructors_spec.hey`).
- On `Int(n)`: returns `n`. On `Bool`: `Int(true) == 1` (`specs/compiler/scalar_constructors_spec.hey`, line 45).
- On `Str`: strict whole-string parsing (no trailing garbage or surrounding whitespace). Default `base = 10`; explicit `base ∈ [2, 36]`; `base = 0` detects `0b`, `0d`, `0o`, `0x` prefixes and leading-zero octal (`'012'` in base 0 -> `10`), otherwise decimal. Matching prefixes are accepted with explicit radices (`Int('-0xFF', 16) == -255`). Oversized text widens to exact `BigInt` (`Int('9223372036854775808')`).
- **Defined aborts:** Malformed text (`Abort(conversion, ...)`), invalid radix (`base != 0` and `base ∉ [2, 36]`, exit 70), or radix supplied with a non-`Str` input (exit 70).
  - Citations: `docs/developers/13-language-reference.md` (lines 264–285), `specs/compiler/scalar_constructors_spec.hey`, `specs/compiler/scalar_base_nonstring_spec.hey`, `specs/compiler/scalar_invalid_base_high_spec.hey`, `specs/language/1423_failure_reasons_name_their_kind.hey`.

### 3.5 Non-Integer `+` and `*` in the Pure Core

The built-in `+` operator follows the **text-join rule** (`docs/developers/operators-and-arithmetic.md`, lines 95–116; `specs/language/1281_operator_operand_types_at_compile.hey`):

| Left | Right | Result |
|---|---|---|
| `Int` | `Int` | Exact sum `Int(a + b)` |
| `Str` | Any pure-core `Val` | `Str`: renders right operand to text and concatenates (`'n=' + [1, 2]` -> `'n=[1,2]'`, `'missing: ' + nil` -> `'missing: nil'`) |
| Any pure-core `Val` | `Str` | `Str`: renders left operand to text and concatenates |
| `Arr` | `Arr` | New `Arr` containing left's elements followed by right's elements (`[1, 2] + [3] == [1, 2, 3]`) |
| Every other pair (e.g., `nil + 1`, `true + 1`, `{a: 1} + 1`, `[1] + 5`, `true + false`) | — | **Error** (compile-time refusal if both types proven; runtime `Abort(arithmetic, ...)` otherwise) |

Additionally, in the pure core:
- `Str * Int` repeats a string (`'ab' * 2 == 'abab'`; `specs/language/1281_operator_operand_types_at_compile.hey`, `specs/language/1298_boxed_arithmetic_runtime_value_dispatch.hey`).
- `Str < Str`, `<=`, `>`, `>=` compare strings lexicographically (`specs/language/1113_string_relational_llvm.hey`, `specs/language/1281_operator_operand_types_at_compile.hey`).

---

## 4. Truthiness and Boolean Logic

### 4.1 Exact Truthiness Predicate

Heyon has a single, universal truthiness rule:

```text
truthy(v) = false    iff  v == Bool(false)  or  v == Nil
truthy(v) = true     for EVERY other value v
```

In particular, **`0`, `''` (empty string), `[]` (empty array), and `{}` (empty record) are ALL truthy**.

- Citations: `docs/developers/13-language-reference.md` (lines 218–220, 266–267), `docs/developers/01-language-guide.md` (line 202), `specs/compiler/scalar_constructors_spec.hey` (lines 37–41).

### 4.2 Boolean Casts and Negation

- `!x` and `not x` both return `Bool(!truthy(x))`; they differ **only** in parse precedence (`!a == b` parses as `(!a) == b`, whereas `not a == b` parses as `not (a == b)`).
- `!!x` and `Bool(x)` both return `Bool(truthy(x))`, and `!!x` is the idiomatic source cast from which HIR infers `Bool`.
  - Citations: `docs/developers/13-language-reference.md` (lines 239–244, 257–267), `docs/developers/operators-and-arithmetic.md` (lines 48–51, 117–119), `specs/language/1475_v614a_ergonomics_operators_worker_sort_secret.hey` (lines 46–51), `specs/compiler/scalar_constructors_spec.hey` (lines 37–41).

### 4.3 Short-Circuiting Boolean Operators (`and`, `or`, `&&`, `||`)

All four boolean binary forms are **strictly short-circuiting** (left operand evaluated first; right operand evaluated ONLY when the left operand does not determine the result):

- `e1 and e2` / `e1 && e2`: evaluate `e1` -> `v1`. If `!truthy(v1)`, do NOT evaluate `e2`. Otherwise evaluate `e2`.
- `e1 or e2` / `e1 || e2`: evaluate `e1` -> `v1`. If `truthy(v1)`, do NOT evaluate `e2`. Otherwise evaluate `e2`.
- `and` binds tighter than `or` (`a and b or c` parses as `(a and b) or c`); `&&` binds tighter than `||` (`a && b || c` parses as `(a && b) || c`).
  - Citations: `docs/developers/13-language-reference.md` (lines 242–243), `docs/developers/operators-and-arithmetic.md` (lines 117–119), `specs/language/1104_boolean_short_circuit.hey`, `specs/language/1204_saybool_and_or_chain_positions.hey`, `specs/language/806_selfhost_boolean_or_and_lowering.hey`.
  - *(Open detail: Return value of `and`/`or`/`&&`/`||` on non-`Bool` operands—operand value vs coerced `Bool`—is tracked in [Section 10, Issue #2](#10-undefined--under-specified-cases).)*

---

## 5. Defined Aborts (Fail-Fast Outcome Model)

Pure-core evaluation is **total over an outcome domain**—there is NO undefined behavior (no UB, no silent poison leakage, no continuing past a failed statement):

```text
Outcome ::= Value(v)               normal expression result
          | Return(v)              early function return propagating up to enclosing `fn`
          | Abort(kind, message)   fail-fast error; terminates the current execution unit immediately
          | Diverge                non-termination (infinite `while`/`until` or non-tail recursion before stack limit)
```

### 5.1 Closed Failure-Kind Taxonomy

Every runtime abort carries a structured reason `"<kind>: <message>"` where `<kind>` is drawn from the closed 8-element set:

```text
FailureKind ::= arithmetic | index | key | conversion | stack_overflow | budget | native | user
```

- Citations: `specs/language/1423_failure_reasons_name_their_kind.hey` (lines 1–6), `specs/language/1431_stdlib_domain_errors_fail_with_kind_arithmetic.hey`.

**Fail-fast propagation law:** Once any subexpression or statement produces `Abort(k, m)`, no subsequent subexpression or statement in the same execution unit runs. *(In the full actor language, an abort terminates only the failing actor and is reported to monitors; in the pure core, it terminates evaluation with `Abort(k, m)`.)*
- Citations: `specs/language/1318_integer_division_by_zero_fails_closed.hey` (lines 44–50), `specs/language/1374_text_byte_reads_fail_fast.hey`, `specs/language/1419_unknown_method_on_a_literal_fails_fast.hey`, `specs/language/1421_nil_plus_fails_fast.hey`.

### 5.2 Complete Pure-Core Abort Table

| Abort Trigger | Failure Kind | Exact Behavior | Citations |
|---|---|---|---|
| **Array OOB read** (`xs[i]` or `get(xs, i)` with `i < 0` or `i >= len(xs)`) | `index` | Fails fast; never returns `nil`. (Use `Collections.get_or(xs, i)` for explicit `nil` fallback.) | `docs/developers/13-language-reference.md` (lines 273–274), `specs/language/1428_index_past_the_end_fails_fast.hey`, `specs/language/1451_unboxed_int_array_oob_negative.hey`, `test/fixtures/differential/list_read_before_start_parameter.hey` |
| **Array OOB write** (`put(xs, i, v)` or `set xs[i] = v` with `i < 0` or `i >= len(xs)`) | `index` | Fails fast (`put array index out of bounds`); never grows the array or drops the store. | `specs/language/1260_dynamic_index_array_put_out_of_bounds.hey`, `specs/language/1423_failure_reasons_name_their_kind.hey`, `specs/language/1453_unboxed_int_array_put_oob_negative.hey` |
| **Range OOB subscript** (`r[i]` after negative normalization outside `[0, len(r))`) | `index` | Fails fast with `index` error. | `specs/language/1471_v614a_range_index_oob_negative.hey` |
| **String byte read OOB / non-string** (`Text.byte_at(s, i)` outside `0 <= i < len(s)`, `Text.starts_with_at?(s, p, i)` outside `0 <= i <= len(s)`) | runtime error (exit 70/1) | Fails fast; nothing after runs. | `specs/language/1374_text_byte_reads_fail_fast.hey` |
| **Integer `/` or `%` by zero** (and `div(a, 0)`) | `arithmetic` | Fails fast (`"/ by zero"` or `"% by zero"`). Never executes bare LLVM `sdiv`/`srem` UB. | `docs/developers/13-language-reference.md` (line 303), `specs/language/1316_division_by_zero_lane_contract.hey`, `specs/language/1318_integer_division_by_zero_fails_closed.hey`, `specs/language/1423_failure_reasons_name_their_kind.hey`, `test/fixtures/conformance/arithmetic_ledger.tsv` (lines 81–90) |
| **Negative bitwise shift** (`x << k` or `x >> k` with `k < 0`) | runtime error (exit 70) | Fails fast with exit status `70`. | `docs/developers/operators-and-arithmetic.md` (line 133), `docs/developers/idiomatic-speed-and-warn-boxed.md` (line 24) |
| **`nil` in arithmetic** (e.g., `nil + 1`) | `arithmetic` | Fails fast naming the side (`arithmetic: the left operand of '+' is nil`). Note: `'label: ' + nil` is text-join, NOT arithmetic. | `specs/language/1421_nil_plus_fails_fast.hey`, `specs/language/070_json_values.hey` |
| **Unsupported operator operand pair** (e.g., `'a' - 1`, `1 + true`, `1 < 'a'`, `[1] + 5`) | compile-time error OR runtime error | Refused at compile time (with `file:line:col`) when both operand types are statically proven; fails fast at run time with the same rule when dynamic. | `docs/developers/operators-and-arithmetic.md` (line 115), `specs/language/050_runtime_error_sub.hey`, `specs/language/1281_operator_operand_types_at_compile.hey` |
| **64-bit `i64` boundary error** | `i64_boundary` *(exact kind tag open; see Sec. 10 #1)* | Fails fast when a value outside `[-2^63, 2^63 - 1]` reaches a site requiring a native `i64` slot. | `docs/developers/13-language-reference.md` (lines 283–285) |
| **Invalid Map key type** (e.g., `{[1.5]: 1}`, `m[1.5]`) | runtime/compile error | Refused: `"a Map key must be a String or an Int, not <Type>"`. | `specs/language/constructs/015_computed_key_must_be_string_or_int.hey`, `specs/language/1274_runtime_typed_subscript_key.hey` |
| **Strict conversion / radix error** (`'12abc'.to_i`, `Int(10, 16)`, `'10'.to_i(37)`) | `conversion` | Fails fast on malformed integer text, invalid radix, or radix with non-string input. | `docs/developers/13-language-reference.md` (lines 267–283), `specs/language/1423_failure_reasons_name_their_kind.hey`, `specs/compiler/scalar_base_nonstring_spec.hey`, `specs/compiler/scalar_invalid_base_high_spec.hey` |
| **Explicit `fail msg`** | `user` | Fails fast with reason `"user: <msg>"` (top-level exit 70). | `specs/language/055_fail_statement.hey`, `specs/language/1423_failure_reasons_name_their_kind.hey` |
| **Arity / callable / bind / unknown method errors** | compile-time or bounded runtime error (exit 70) | Calling a non-callable, wrong positional/named arity, over-binding `bind`, invalid spread target, or unknown method on a literal fails fast. | `docs/developers/functions-and-callables.md` (line 109), `specs/language/953_callable_arity_negative.hey`, `specs/language/954_callable_bind_negative.hey`, `specs/language/1419_unknown_method_on_a_literal_fails_fast.hey`, `specs/compiler/1104_get_builtin_arity_semantic_boundary_contract.hey`, `specs/language/function_params/920..980` |
| **Stdlib domain error** (e.g., negative `Math.sqrt`, non-positive `Math.log`) | `arithmetic` | Fails fast with kind `arithmetic`. | `specs/language/1431_stdlib_domain_errors_fail_with_kind_arithmetic.hey` |
| **Runaway recursion** | `stack_overflow` | Fails fast with kind `stack_overflow` at safepoint. | `specs/language/1414_runaway_recursion_fails_its_actor_only.hey`, `specs/language/1423_failure_reasons_name_their_kind.hey` |

---

## 6. Evaluation Order and Control Flow

### 6.1 Statement Sequencing

Statements inside a block execute strictly top-to-bottom. A `return` or `Abort` immediately stops executing the remaining statements in the block.
- Citations: `specs/language/020_set_and_control_flow.hey`, `specs/language/789_native_program_bare_return_backend.hey`.

### 6.2 Call Arguments and Parameter Defaults

1. **Arguments evaluate left-to-right in written source order**, *before* being bound to parameters by position or name. For example, in `consume(b: trace('second', 2), a: trace('first', 1))`, `trace('second', 2)` executes BEFORE `trace('first', 1)`.
   - Citation: `specs/language/function_params/160_named_arguments_in_written_order.hey`.
2. **Parameter order in declarations is fixed:** (1) required positional, (2) optional positional, (3) positional rest `...rest`, (4) required named `k:`, (5) optional named `k: default`, (6) named rest `...named_rest`. Out-of-order declarations are rejected statically.
   - Citations: `docs/developers/13-language-reference.md` (lines 79–87), `docs/developers/01-language-guide.md` (lines 128–137), `specs/language/function_params/900_refuse_out_of_order.hey`.
3. **Default expressions evaluate left-to-right at call time**, only for omitted parameters, and may reference earlier parameters in the same parameter list. Referencing a later parameter or self is rejected statically.
   - Citations: `docs/developers/13-language-reference.md` (line 87), `docs/developers/functions-and-callables.md` (line 17), `specs/language/function_params/030_default_reads_earlier.hey`, `specs/language/function_params/910_refuse_default_reads_later.hey`.
4. **Receiver chains evaluate inside-out (left-to-right along the chain):** `a.f(x).g(y)` desugars to `g(f(a, x), y)`, so `f(a, x)` produces the receiver passed as argument 1 to `g`.
   - Citations: `docs/developers/modules-and-packages.md` (lines 125–136), `docs/developers/collection-method-sugar.md` (lines 38–53), `specs/language/1054_call_result_receiver_chains.hey`.

### 6.3 Branching (`if`/`elsif`/`else` and `case`/`when`)

- **`if` / `elsif` / `else`:** Conditions are evaluated in source order until the first truthy condition is found; only that branch's body executes. `elsif c` is defined as exact syntactic sugar for `else` followed by a nested `if c` sharing the single closing `end`.
  - Citations: `docs/developers/13-language-reference.md` (lines 201–203), `specs/language/1384_elsif.hey`.
- **`case` / `when` / `else`:** Desugars before HIR to:
  ```heyon
  let <fresh> = subject
  if <fresh> == v1 or <fresh> == v2
    arm1_body
  elsif <fresh> == v3
    arm2_body
  else
    else_body
  end
  ```
  The subject is evaluated **exactly once**. Arms are tested in source order using `==`, never fall through, and if no arm matches and `else` is omitted, nothing runs. Duplicate `Int` or `String` literals across arms of the same `case` are rejected at compile time.
  - Citations: `docs/developers/13-language-reference.md` (lines 205–214), `specs/language/1385_case_when.hey`.

### 6.4 Loops (`while`, `until`, `for`)

- **`while cond ... end`**: evaluates `cond`; while `truthy(cond)`, executes body and repeats.
- **`until cond ... end`**: evaluates `cond`; while `!truthy(cond)`, executes body and repeats (`specs/language/683_typed_ir_until_loop_backend.hey`).
- **`for item in coll ... end`**: evaluates `coll` **once** (producing an immutable snapshot of the array or range), then binds `item` (or destructures it) for each element in order. Rebinding the source variable inside the loop (`set snap = push(snap, 999)`) does NOT alter the elements visited by the active `for` loop.
  - Citations: `docs/developers/13-language-reference.md` (lines 190–196), `specs/language/1450_unboxed_homogeneous_arrays.hey` (lines 168–176), `specs/language/1470_v614a_closed_ranges.hey`.

### 6.5 Block Values and `return`

- **`return expr`** evaluates `expr` and immediately exits the enclosing function with `Return(v)`.
- **Bare `return`** exits the enclosing `program` or function immediately (`specs/language/789_native_program_bare_return_backend.hey`).
- **Implicit tail expression value:** A function body whose final construct is an expression—or an `if`/`else` whose branches end in expressions—returns that expression's value without requiring an explicit `return` keyword (`specs/language/060_functions.hey` lines 21–23; `specs/language/1120_llvm_expression_closure.hey`).
- **Self-tail-call elimination (TCE):** Scalar `i64` self-tail calls lower to `tail.self` / LLVM `musttail` as an optimization, preserving identical pure-core functional semantics (`docs/developers/self-tail-call-elimination.md`, `specs/language/1110_self_tail_call_elimination.hey`).
  - *(Open detail: Return value when a function falls off the end after a non-expression statement is tracked in [Section 10, Issue #9](#10-undefined--under-specified-cases).)*

---

## 7. Receiver-Call Resolution and Module Boundaries

Heyon has **no classes, no inheritance, no prototype chain, and no runtime method table**. Every dotted expression is resolved statically by `HeyNames` and `HeyHirInference`—except where a dynamic `Value` record requires a runtime own-key check first.

### 7.1 Module Exposure & Import Rules

| Mechanism | Semantic Effect | Citations |
|---|---|---|
| **`exposes name forms: [...]`** | Declares a module's public surface. Supported forms: `:qualified`, `:unqualified`, `:dotted`, `:property`, `:infix`. Omitted declarations are sealed against external import selectors (`import_selects_unexposed_name`, severity `error`). | `docs/developers/13-language-reference.md` (lines 95–110), `docs/developers/modules-and-packages.md` (lines 5–28), `specs/compiler/1272_module_exposure_boundary_contract.hey`, `specs/compiler/1021_call_result_receiver_chains_contract.hey` |
| **`private fn` / `private let`** | Explicitly internal to its declaring file or module; inaccessible to external callers. | `docs/developers/visibility-and-private-imports.md`, `specs/language/834_private_functions_positive.hey`, `specs/language/835_private_visibility_negative.hey`, `specs/language/1476_v614a_module_imports_c1_c6.hey` |
| **`within: :package`** | Permits access across modules in the same package while refusing external `pkg:` importers. | `specs/language/1476_v614a_module_imports_c1_c6.hey` (C3) |
| **`exposes old as new deprecated: 'msg'`** | Publishes an alias with a deprecation warning on use. | `specs/language/1476_v614a_module_imports_c1_c6.hey` (C6) |
| **Bare `import`** | Creates namespace-only qualified access (`Module.f(...)`); does NOT inject names into lexical scope. | `docs/developers/modules-and-packages.md` (lines 30–41) |
| **`as Alias`** | Renames the imported module namespace locally. | `docs/developers/modules-and-packages.md` (lines 43–53) |
| **`exposing: [a, b as c]` / `exposing: *`** | Adopts selected public bindings (and their exposed forms) into the importing file's lexical scope. Optional `forms: [...]` narrows the adopted forms. Import effects are **strictly file-local** and **never transitively re-exported** unless explicitly re-exposed in a facade module. | `docs/developers/modules-and-packages.md` (lines 55–88, 155–175), `docs/developers/visibility-and-private-imports.md` |
| **`conceals: [name]`** | Removes selected adopted or outer-prelude bindings (`stdlib:BuiltIns` / `HeyPrelude`) from the current lexical scope without removing qualified access. | `docs/developers/modules-and-packages.md` (lines 90–98), `specs/compiler/1278_default_outer_exposure_authority_contract.hey` |
| **`::RootModule.f()`** | Root-qualified lookup escaping a nested module namespace (e.g., `::RootLib.tag()` inside `module App.RootLib`). | `specs/language/1476_v614a_module_imports_c1_c6.hey` (C4) |
| **Lexical shadowing vs cross-module ambiguity** | Inner lexical bindings (locals, parameters) beat outer scopes and same-named module namespaces (`specs/language/1053_lexical_module_shadowing.hey`, `specs/compiler/1278_default_outer_exposure_authority_contract.hey`). Importing the same name from two distinct modules into one scope fails closed (`ambiguous_import_binding`, `specs/compiler/1273_module_import_ambiguity_contract.hey`, `specs/language/1476_v614a_module_imports_c1_c6.hey` C5). | See also [Section 10, Issue #11](#10-undefined--under-specified-cases) for migration-open modules and doc conflict. |

### 7.2 Dotted Access Disambiguation (`x.name` and `x.name(args...)`)

Every dotted access or call resolves according to four ordered rules:

```text
  x.name          (bare-dot property/field access)
   ├─ 1. If x is a Record AND has own key 'name' -> reads x['name']  (own key ALWAYS wins!)
   ├─ 2. If x is a non-Record scalar/container (or Record lacking key 'name') AND
   │     `name` resolves to a :property / native receiver accessor -> calls accessor(x)
   └─ 3. Note: `x['name']` (brackets) ALWAYS reads the exact Record key, never an accessor.

  x.name(a1, ...) (dotted call)
   ├─ 1. Callable field: if `x.name` selects a field holding a Callable `f`,
   │     evaluates f(a1, ...) WITHOUT inserting `x` as argument 1.
   ├─ 2. Imported `:dotted` receiver function: resolves statically to `fn_id(x, a1, ...)`
   │     with `x` inserted as argument 1 and explicit arguments preserved in source order.
   ├─ 3. Collision between callable field and imported `:dotted` form: lexical nearest/latest
   │     rule selects the winner and emits a compile-time warning with both locations.
   └─ 4. Same-name `:dotted` methods on distinct receiver types (e.g. Int vs Str, Bytes vs Text):
         HIR dispatches by the inferred static type of argument 1 (`x`), with no source
         type annotations required.
```

Specific pinned cases:
- **Record own keys beat stdlib `:property` accessors**—even for reserved names like `len`, `keys`, `values`, `items`, `to_json`, `minutes`, `empty`, `sort`, and even when the record arrives through a dynamic `Value` parameter (`docs/developers/object-field-access.md` lines 31–36; `specs/language/1255_record_own_items_key_wins.hey`; `specs/language/1257_documented_reserved_properties_unchanged.hey`; `specs/language/1504_type_directed_receiver_and_property_dispatch.hey`).
- **`.to_s` and `.to_i` on non-object receivers** (`'card_1'.to_s`, `'12'.to_i`, `4.to_s`) ALWAYS route through receiver conversion sugar and NEVER fall through to object-field `get` (`specs/language/1251_receiver_to_s_is_never_object_field_get.hey`).
- **Receiver binding precedence:** Postfix member/call/index binds tighter than all infix operators (level 16), so `'flag: ' + user.has?('city')` parses as `'flag: ' + (user.has?('city'))` (`specs/language/1105_receiver_method_operator_precedence.hey`, `specs/compiler/1073_receiver_method_operator_precedence_contract.hey`).
- **Callable fields do NOT prepend the receiver:** `let action = {run: process}; action.run(payload)` calls `process(payload)`, NOT `process(action, payload)` (`docs/developers/object-field-access.md` lines 49–58).
- **HIR carries the final decision:** Each resolved call carries its canonical `(unit_id, node_id)` symbol identity (and semantic operation ID if builtin), so `put(m, k, v)` and `m.put(k, v)` lower identically (`docs/developers/modules-and-packages.md` lines 137–138; `specs/compiler/1274_resolved_symbol_identity_contract.hey`).

---

## 8. Operator Binding, Overridable Operators, and Why Verification Targets HIR

### 8.1 Closed Operator Registry

Heyon's operator surface is **closed**: modules cannot invent new punctuation, nor alter any operator's precedence, associativity, or prefix/infix/postfix form. The tokenizer emits `-` without deciding prefix vs. infix; parser context selects the form (`docs/developers/13-language-reference.md` line 235; `docs/developers/operators-and-arithmetic.md` lines 1–4, 174–186; `compiler/generated/HeyOperatorTokens.hey`; `compiler/generated/final_syntax/HeyFinalSyntaxOperators.hey`).

| Operator Class | Operators | Overridable (`HeyFinalSyntaxOperators.read_overridable`)? |
|---|---|---|
| **State update / assignment** | `=` `+=` `-=` `*=` `/=` `%=` (IDs 1–6) | **No** (`false`) |
| **Boolean** | `or` `\|\|` `and` `&&` `!` `not` (IDs 7–10, 31–32) | **Yes** (`true`) |
| **Comparison** | `==` `!=` `<` `<=` `>` `>=` (IDs 11–16) | **Yes** (`true`) |
| **Range & spread** | `..` `..<` `...` (IDs 17–19) | **Yes** (`true`) |
| **Bitwise** | `\|` `^` `&` `<<` `>>` (IDs 20–24) | **Yes** (`true`) |
| **Arithmetic** | `+` `-` `*` `/` `%` `**` (IDs 25–30) | **Yes** (`true`) |
| **Concurrency prefix** | `await` `spawn` (IDs 33–34) | **No** (`false`) |
| **Postfix structural** | `.` `()` `[]` (IDs 35–37) | **No** (`false`) |

- Citations: `compiler/generated/final_syntax/HeyFinalSyntaxOperators.hey` (lines 8–102, 214–217), `docs/developers/operators-and-arithmetic.md`.

### 8.2 File-Local Import-Scoped Operator Binding

A module may expose a named function as an infix operator:

```heyon
module MathExtensions
  fn pow(base, exponent)
    # custom implementation
  end

  exposes pow forms: [:qualified, :unqualified, :infix] infix: '**'
end
```

When a file imports `MathExtensions` with `exposing: [pow]` (and without excluding `:infix` via `forms:`), the resolver (`HeyNames`) binds infix `**` sites visible in that lexical scope to `MathExtensions.pow` (`docs/developers/13-language-reference.md` lines 106–110, 235; `docs/developers/operators-and-arithmetic.md` lines 174–186; `docs/developers/modules-and-packages.md` lines 141–154).

Importantly:
- The override is **strictly file-local and lexical**—other files in the same program continue using the built-in `**`.
- The override **never changes parse shape** (precedence, associativity, or operand count).

### 8.3 Why Formal Verification MUST Operate on Resolved HIR Bindings

Suppose a verifier attempted to interpret raw source AST directly, hardcoding `a ** b` as built-in integer exponentiation or `x.sort()` as `Arrays.sort(x)`:

1. **Unsound on operator overrides:** In File A, `a ** b` resolves to built-in `OP_POW`; in File B (which imports `MathExtensions` with `:infix`), the exact same surface tokens `a ** b` resolve to a call to user function `(unit_MathExtensions, node_pow)(a, b)`.
2. **Unsound on `conceals:` and shadowing:** A file may conceal a prelude built-in (`import 'stdlib:BuiltIns' conceals: [length]`) or shadow `get` with a parameter (`specs/compiler/1278_default_outer_exposure_authority_contract.hey`).
3. **Unsound on receiver dispatch:** `x.tag()` resolves to `IntTag.tag(x)` or `StrTag.tag(x)` based on HIR-inferred receiver type (`specs/language/1504_type_directed_receiver_and_property_dispatch.hey`).
4. **Unsound on `elsif`/`case` desugaring:** Core AST still carries surface sugar; HIR has already lowered `elsif` and `case` into canonical `if`/`else` trees with fresh hidden bindings (`docs/developers/compiler-phases.md`).

**Normative verification invariant:** Every formal semantics, translation validator, or proof checker for Heyon MUST ingest **resolved Typed HIR** (where every identifier, operator, and receiver call carries its numeric `(unit_id, node_id)` target or closed built-in semantic operation ID) and NEVER inspect surface operator spellings or identifier strings to guess semantics.

---

## 9. Dynamic Records and Absence of Source Type Annotations

### 9.1 Dynamic, Open, Insertion-Ordered Records

Records in Heyon are NOT fixed nominal structs or classes. They are dynamic, open, immutable maps:

- **Keys:** Any `Str` or `Int` (including `BigInt`). Static identifier keys `{name: 'Ada'}` create string keys; computed keys `{[expr]: v}` evaluate `expr` at runtime and reject any key that is neither `Str` nor `Int` (`specs/language/1472_v614a_computed_object_keys.hey`, `specs/language/constructs/015_computed_key_must_be_string_or_int.hey`).
- **Insertion order:** Preserved across `keys`, `values`, `entries`, `to_json`, `put`, `merge`, `del`, and capacity growth past 32 entries:
  - Inserting a new key appends it to the end.
  - Overwriting an existing key via `put`, `merge`, or `set m[k] = v` **keeps its original position**.
  - Deleting a key preserves the relative order of remaining keys; **deleting and reinserting moves the key to the end**.
  - Citations: `specs/language/1146_object_insertion_order_representation.hey`, `specs/language/1425_maps_keep_insertion_order.hey`.
- **Missing key reads:** `get(rec, 'absent')` and `rec['absent']` return `nil` (unlike OOB array reads, which abort). Reading an `Int` key on a record containing only `'1'` returns `nil` (`specs/language/070_json_values.hey`, `specs/language/1274_runtime_typed_subscript_key.hey`).
- **Spread updates:** `{...base, k: v}` creates a new record copying `base`'s entries in order and updating/appending subsequent keys without mutating `base` (`docs/developers/immutable-object-style.md`, `specs/language/1472_v614a_computed_object_keys.hey`).
- **Internal shape specialization is transparent:** Records with identical key layouts share an internal `shape_id` for fast inline-cached field access (`specs/language/1105_receiver_method_operator_precedence.hey`, `specs/language/1369_shaped_record_layout.hey`). Pure-core semantics depends only on keys and values, not `shape_id`.

### 9.2 Absence of Source Type Annotations (Casts Convey Type)

Heyon is **strongly typed in the compiler** (`HeyHirInference`, `#TypeTuple` call-instance specialization, MIR-SSA physical types), yet **user-facing `.hey` source code NEVER contains type annotations**:

- Writing parameter, return, or local type annotations (`fn f(x: Int) -> Int`, `let x: Int = 1`, `let msg: String = 'hi'`) is **forbidden and rejected at compile time** with `"a program does not write types"`.
- The retired private type-annotation experiment has been removed from source, docs, and sidecars.
- Citations: `docs/developers/13-language-reference.md` (lines 248–298), `specs/compiler/965_user_source_type_syntax_absent_contract.hey`, `specs/compiler/1037_private_type_experiment_removed_contract.hey`, `specs/language/1474_v614a_type_annotations_retired.hey`.

Instead, **explicit casts** convey types both operationally and to HIR inference:

| Source Cast | Operational Semantics | HIR Inferred Type | Citation |
|---|---|---|---|
| `!!x` / `Bool(x)` | Projects `x` via `truthy(x)` to `Bool` | `Bool` | `docs/developers/13-language-reference.md` (lines 257–267), `specs/compiler/scalar_constructors_spec.hey` |
| `x.to_i` / `Int(x)` | Strict conversion to `Int` (widening to `BigInt`, failing on malformed text or `i64` boundary when native slot required) | `Int` (scalar `i64` when bounded) | `docs/developers/13-language-reference.md` (lines 260, 264–289), `specs/compiler/scalar_constructors_spec.hey` |
| `x.to_s` / `String(x)` | Renders `x` to `Str` | `Str` | `docs/developers/13-language-reference.md` (lines 261, 265), `specs/compiler/scalar_constructors_spec.hey` |
| `x.to_f` / `Float(x)` | Strict conversion to `Float` *(outside pure core)* | `Float` | `docs/developers/13-language-reference.md` (lines 262, 265), `specs/compiler/scalar_constructors_spec.hey` |

**Implication for formal verification:** A single source function `fn add(a, b) return a + b end` has no source signature, so HIR may specialize it into multiple typed call instances (`@t0.add#i64_i64`, `@t0.add#str_i64`, `@t0.add#boxed_boxed`). Formal verification must verify that **every specialized HIR/MIR instance is a sound refinement of the untyped dynamic semantics on its restricted input domain** (including preserving identical aborts!).

---

## 10. Undefined / Under-Specified Cases

Every item below was checked directly against `docs/`, `specs/language/`, `specs/compiler/`, `compiler/generated/`, and `test/fixtures/` in commit `3071f91`. None of these corner cases is currently pinned by an executable language spec (or existing docs and specs conflict). **Formal verification must NOT silently invent answers for these cases**; each requires either a maintainer ruling + new conformance spec or an explicit conservative side-condition in proofs.

| # | Corner Case | What Is Pinned Today | What Is Missing or Conflicting | Files Checked |
|---|---|---|---|---|
| **1** | **Exact sites triggering `Abort(i64_boundary)`** | `13-language-reference.md` (L283–285) states oversized integers fail fast with a 64-bit boundary error when a native `i64` slot is required. | No spec enumerates *which* pure-core operations require a native `i64` slot (e.g., `arr[big]`, `put(arr, big, v)`, `big1 .. big2`, `'a' * big`, `x << big`, `x >> big`, `to_i(big)`), nor pins the exact `FailureKind` (`arithmetic` vs `conversion` vs `index`) or exit status. | `docs/developers/13-language-reference.md`, `specs/language/1424`, `1523`, `1547` |
| **2** | **Non-`Bool` return value of `and` / `or` / `&&` / `||`** | Short-circuiting is pinned for `Bool` operands (`1104`, `1204`). `operators-and-arithmetic.md` (L119) calls `&&`/`||` "value-oriented". | No spec pins whether `nil or 'fallback'` or `1 and 'ok'` returns the winning operand (`'fallback'`, `'ok'`) or coerces to `Bool` (`true`), nor whether `&&`/`||` differ from `and`/`or` in return type. | `docs/developers/operators-and-arithmetic.md`, `specs/language/1104`, `1204`, `806` |
| **3** | **Precedence of `not` vs `&&`/`\|\|`, and associativity of `**`** | `not a == b` parses as `not (a == b)` (`1475`). | **Doc vs. compiler-table conflict:** `operators-and-arithmetic.md` (L24–41, 87–93) & `13-language-reference.md` (L246) place `not` at level 2 (looser than `\|\|`/`&&`) and declare `**` **non-associative**. `HeyFinalSyntaxOperators.hey` (L141–148, 208) places `not` at level 4 (tighter than `&&`/`\|\|`) and returns `'right'` associativity for `**`. No spec tests `not a && b` or `2 ** 3 ** 2`. | `docs/developers/operators-and-arithmetic.md`, `docs/developers/13-language-reference.md`, `compiler/generated/final_syntax/HeyFinalSyntaxOperators.hey` |
| **4** | **Evaluation order inside compound expressions** | Call arguments evaluate in written left-to-right order (`function_params/160`); defaults evaluate left-to-right (`function_params/030`). | No spec pins evaluation order when subexpressions can abort in: (a) binary operators `e1 + e2`, (b) array literals `[e1, e2]` & spreads `[...e1, e2]`, (c) record literals `{[k1()]: v1(), [k2()]: v2()}` and duplicate keys in one literal (`{a: 1, a: 2}`: last-wins or compile error?), or (d) receiver vs arguments in `recv().m(arg())`. | `specs/language/function_params/160`, `030`, `specs/language/1472` |
| **5** | **`nil` field access and `nil` indexing** | `nil + 1` aborts with `arithmetic` (`1421`); `== nil` / `!= nil` check runtime representation (`1366`); missing key on `{}` returns `nil` (`070`). | No spec pins `nil.foo`, `nil[0]`, `nil['a']`, or `get(nil, 'a')`—specifically whether they abort (and with which `FailureKind`) or return `nil`. | `specs/language/1421`, `1366`, `070`, `1428` |
| **6** | **Direct String indexing `s[i]` and negative indexing across container types** | Ranges normalize negative indices (`(10..<15)[-1] == 14`, `1470`). Arrays abort on negative indices (`1451`, `1260`, `list_read_before_start_parameter.hey`). `Text.byte_at` reads UTF-8 bytes and aborts OOB (`1373`, `1374`). | `13-language-reference.md` (L273) says OOB indexing on "arrays, strings, and `Bytes`" fails fast, but no spec pins direct `s[i]` on `String`: whether it is supported, whether it indexes bytes or Unicode codepoints, whether it returns a `Str` or `Int`, and how negative `i` behaves on `String`. | `docs/developers/13-language-reference.md`, `specs/language/1373`, `1374`, `1451`, `1470` |
| **7** | **Local `set` scope & nested indexed `set`** | `13-language-reference.md` (L60) allows local accumulators; specs `020`, `1201`, `1425`, `1475` use local/param `set` and `set m[k] = v`. | **Doc vs. spec conflict:** `operators-and-arithmetic.md` (L153–172) and `01-language-guide.md` (L27–39) claim `set` is illegal on locals/parameters/fields and restricted to actor `state`. Also unpinned: compound local updates (`set x += 1`) outside actors, and nested indexed updates (`set a[0][1] = v`). | `docs/developers/operators-and-arithmetic.md`, `docs/developers/01-language-guide.md`, `docs/developers/13-language-reference.md`, `specs/language/020`, `1201`, `1425`, `1475` |
| **8** | **Destructuring mismatch & failure semantics** | `13-language-reference.md` (L56–60) & `01-language-guide.md` (L83–92) introduce `let [a, b] = ...`, `let {x, y} = ...`, and `for {k} in ...`. | No spec pins behavior on: (a) destructuring a non-Array / non-Record (e.g., `nil` or `Int`), (b) array length mismatch (fewer vs more elements than pattern bindings), (c) missing key in record destructuring (`nil` vs `Abort(key, ...)`), or (d) nested/rest destructuring patterns. | `docs/developers/13-language-reference.md`, `docs/developers/01-language-guide.md`, `specs/language/` |
| **9** | **Implicit return value when falling off a function body** | Tail expression and `if`/`else` expression return values are pinned (`060`, `1120`); bare `return` in `program` is pinned (`789`). | No spec pins the return value of a function that reaches `end` after a non-expression statement (`set`, `while`, `for`, `if` without `else`, or bare `return` inside `fn`)—specifically whether it is guaranteed to return `nil`. | `specs/language/060`, `789`, `1120` |
| **10** | **Integer `**` edge cases & `String * Int` edge cases** | `operators-and-arithmetic.md` (L85) says `**` keeps whole results whole and negative/fractional exponents *may* produce decimals; `1281` pins `'ab' * 2 == 'abab'`. | No spec pins `0 ** 0`, `2 ** -1` (whether integer `**` with negative exponent produces `Float` or aborts in pure-Int contexts), huge `BigInt ** BigInt` resource/budget aborts, `'ab' * 0`, `'ab' * -1` (empty string vs abort), or `2 * 'ab'` (allowed vs rejected). | `docs/developers/operators-and-arithmetic.md`, `specs/language/1281`, `1298` |
| **11** | **Module default exposure & same-scope import conflict** | `1272` seals modules that have an `exposes` clause and fails closed on unexposed imports; `1273` and `1476` (C5) fail closed on cross-module import ambiguity (`ambiguous_import_binding`). | **Two explicitly open maintainer questions in `1272`:** (a) whether a module with NO `exposes` clause defaults to open or sealed (currently `migration_open_modules`), and (b) whether `exposes` is position-independent (A2) or order-dependent. **Doc vs. spec conflict:** `modules-and-packages.md` (L102–107) says later same-scope imports override earlier ones with a warning, whereas `1273` & `1476` (C5) reject cross-module collisions as an error. | `docs/developers/modules-and-packages.md`, `specs/compiler/1272`, `1273`, `specs/language/1476` |
| **12** | **End-to-end semantics of overridable operators** | `HeyFinalSyntaxOperators.hey` marks IDs 7–32 (including `and`, `or`, `&&`, `\|\|`, `..`, `..<`, `...`, `not`, `!`) as overridable; `HeyNames.hey` wires `:infix` imports. | No executable spec in `specs/language/` runs `exposes f infix: '...'` end-to-end. Unpinned: (a) whether overriding a short-circuit operator (`and`/`or`/`&&`/`\|\|`) makes it eager (normal call) or preserves short-circuiting, (b) how prefix vs infix overrides of `-` or `...` are declared/disambiguated, and (c) whether two files importing different operator overrides into a shared generic helper preserve caller vs callee lexical scope (expected: callee lexical scope, but untested). | `docs/developers/operators-and-arithmetic.md`, `compiler/generated/final_syntax/HeyFinalSyntaxOperators.hey`, `stdlib/HeyNames.hey` |
| **13** | **Anonymous `fn(...) ... end` lexical capture** | `1475` uses non-capturing `fn(a, b) return b - a end`; `952` and `functions-and-callables.md` document `bind(f, arg...)` for owned value capture. | No spec pins whether anonymous `fn` literals may capture enclosing lexical `let` bindings (or `set`-rebound locals—and if so, whether by snapshot value or mutable cell), or whether capture outside `bind` is forbidden. | `docs/developers/functions-and-callables.md`, `specs/language/952`, `1475` |
| **14** | **Exit-code uniformity (`70` vs `1`) and static-refusal vs runtime-abort boundary** | Some runtime aborts expect exit `70` (`055`, `1260`, `1419`, `953`, `954`), `1421` expects exit `1`, and `1318`/`1374` accept `70 or 1`. `1281`/`050` refuse statically proven invalid operator pairs at compile time. | Exit status across abort kinds is not yet unified to a single normative code. Also, because static refusal depends on how sharply HIR inference proves operand types, an expression rejected at compile time in one optimization level could abort at runtime in a less-sharp analysis unless the static-rejection predicate is formally separated from runtime semantics. | `specs/language/050`, `055`, `1260`, `1281`, `1318`, `1374`, `1419`, `1421` |
| **15** | **`InlineInt` / `BigInt` key lookup parity in Records** | `1425` pins BigInt map keys (`99999999999999999999`), `1274` pins `Int` vs `Str` key separation, `1446`/`1447` pin nested equality. | No spec pins round-trip lookup and equality when an identical integer value crosses representations as a Record key (e.g., inserting via a `BigInt` expression that folds back to `i64`/`InlineInt` like `(4611686018427387903 + 1) - 1` and looking up with literal `4611686018427387903`), nor how `Int`/`BigInt` Record keys serialize under `to_json` (JSON permits only string keys). | `specs/language/1425`, `1274`, `1446`, `1447`, `1523` |

---

## 11. Normative Source Index

All rules above were verified directly against the following files in `/Users/jthomas/dev/heyon` (commit `3071f91`, `v0.1.14`):

### Developer & Human Design Docs
- `docs/developers/01-language-guide.md`
- `docs/developers/13-language-reference.md`
- `docs/developers/operators-and-arithmetic.md`
- `docs/developers/immutable-object-style.md`
- `docs/developers/object-field-access.md`
- `docs/developers/functions-and-callables.md`
- `docs/developers/modules-and-packages.md`
- `docs/developers/visibility-and-private-imports.md`
- `docs/developers/collection-method-sugar.md`
- `docs/developers/iteration-and-collections.md`
- `docs/developers/compiler-phases.md`
- `docs/developers/idiomatic-speed-and-warn-boxed.md`
- `docs/developers/self-tail-call-elimination.md`
- `docs/developers/reserved-words.md`
- `docs/developers/multiline-strings.md`
- `docs/humans/language-conformance.md`
- `docs/humans/compiler-pipeline.md`
- `docs/humans/design/43-plumbing-porcelain-data-model-rfc.md`

### Language & Compiler Specs
- **Core values, control flow, functions:** `specs/language/010_values_and_expressions.hey`, `020_set_and_control_flow.hey`, `055_fail_statement.hey`, `060_functions.hey`, `070_json_values.hey`, `076_json_arrays.hey`, `077_json_full_values.hey`, `080_modules.hey`, `789_native_program_bare_return_backend.hey`, `806_selfhost_boolean_or_and_lowering.hey`, `1104_boolean_short_circuit.hey`, `1120_llvm_expression_closure.hey`, `1204_saybool_and_or_chain_positions.hey`, `1384_elsif.hey`, `1385_case_when.hey`, `1470_v614a_closed_ranges.hey`, `1471_v614a_range_index_oob_negative.hey`, `1473_v614a_multiline_continuation.hey`
- **Parameters & callables:** `specs/language/function_params/030_default_reads_earlier.hey`, `160_named_arguments_in_written_order.hey`, `900_refuse_out_of_order.hey`, `910_refuse_default_reads_later.hey`, `specs/language/950_callable_values_and_dispatch.hey`, `952_bound_callable_closure.hey`, `953_callable_arity_negative.hey`, `954_callable_bind_negative.hey`, `specs/compiler/1104_get_builtin_arity_semantic_boundary_contract.hey`, `specs/language/1435_builtins_every_arity.hey`
- **Integers, arithmetic, bitwise, conversions:** `specs/language/050_runtime_error_sub.hey`, `1281_operator_operand_types_at_compile.hey`, `1298_boxed_arithmetic_runtime_value_dispatch.hey`, `1314_arith_lane_convergence_core.hey`, `1316_division_by_zero_lane_contract.hey`, `1318_integer_division_by_zero_fails_closed.hey`, `1378_boxed_int_arithmetic_every_lane.hey`, `1386_native_bitwise_swar_binary_u64.hey`, `1421_nil_plus_fails_fast.hey`, `1424_int_literal_beyond_int64_is_big.hey`, `1431_stdlib_domain_errors_fail_with_kind_arithmetic.hey`, `1475_v614a_ergonomics_operators_worker_sort_secret.hey`, `1523_checked_i64_overflow_and_inline_smi.hey`, `1547_v0112_smi_fast_path_and_bigint_overflow.hey`, `specs/compiler/scalar_constructors_spec.hey`, `specs/compiler/scalar_base_nonstring_spec.hey`, `specs/compiler/scalar_invalid_base_high_spec.hey`, `test/fixtures/conformance/arith_lane_convergence_core.hey`, `test/fixtures/conformance/arithmetic_ledger.tsv`, `test/regression_int_min_div_mod_overflow.sh`
- **Strings, arrays, records, immutability, equality, OOB:** `specs/language/1113_string_relational_llvm.hey`, `1146_object_insertion_order_representation.hey`, `1147_object_value_semantics_across_sizes.hey`, `1200_value_graph_acyclicity_tripwire.hey`, `1201_param_rebind_value_semantics.hey`, `1220_cow_uniqueness_barrier.hey`, `1260_dynamic_index_array_put_out_of_bounds.hey`, `1263_inplace_indexed_store_value_semantics.hey`, `1274_runtime_typed_subscript_key.hey`, `1366_nil_comparison_meaning.hey`, `1373_text_byte_reads.hey`, `1374_text_byte_reads_fail_fast.hey`, `1414_runaway_recursion_fails_its_actor_only.hey`, `1423_failure_reasons_name_their_kind.hey`, `1425_maps_keep_insertion_order.hey`, `1428_index_past_the_end_fails_fast.hey`, `1429_string_nul_stored_length.hey`, `1446_nested_container_equality.hey`, `1447_nested_numeric_equality_matches_bare.hey`, `1450_unboxed_homogeneous_arrays.hey`, `1451_unboxed_int_array_oob_negative.hey`, `1453_unboxed_int_array_put_oob_negative.hey`, `1472_v614a_computed_object_keys.hey`, `specs/language/constructs/015_computed_key_must_be_string_or_int.hey`, `test/fixtures/differential/list_read_before_start_parameter.hey`
- **Modules, receiver dispatch, operators, no source type annotations:** `specs/language/834_private_functions_positive.hey`, `835_private_visibility_negative.hey`, `1053_lexical_module_shadowing.hey`, `1054_call_result_receiver_chains.hey`, `1105_receiver_method_operator_precedence.hey`, `1251_receiver_to_s_is_never_object_field_get.hey`, `1255_record_own_items_key_wins.hey`, `1257_documented_reserved_properties_unchanged.hey`, `1419_unknown_method_on_a_literal_fails_fast.hey`, `1474_v614a_type_annotations_retired.hey`, `1476_v614a_module_imports_c1_c6.hey`, `1504_type_directed_receiver_and_property_dispatch.hey`, `specs/compiler/965_user_source_type_syntax_absent_contract.hey`, `specs/compiler/1021_call_result_receiver_chains_contract.hey`, `specs/compiler/1037_private_type_experiment_removed_contract.hey`, `specs/compiler/1073_receiver_method_operator_precedence_contract.hey`, `specs/compiler/1272_module_exposure_boundary_contract.hey`, `specs/compiler/1273_module_import_ambiguity_contract.hey`, `specs/compiler/1274_resolved_symbol_identity_contract.hey`, `specs/compiler/1278_default_outer_exposure_authority_contract.hey`, `compiler/generated/HeyOperatorTokens.hey`, `compiler/generated/final_syntax/HeyFinalSyntaxOperators.hey`
