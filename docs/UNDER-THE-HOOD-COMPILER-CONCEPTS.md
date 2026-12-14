# Under the Hood: Every Compiler & Runtime Concept Behind JAyoTee

> **Who this guide is for:** Curious developers who have never written a compiler (or haven't touched one since college) and want to actually *understand* why JAyoTee feels like Ruby to write, compiles to tiny standalone native binaries, runs without garbage-collection pauses, and pushes math onto Apple Silicon AMX, Metal, and CUDA.
>
> **How to read it:** Every concept below follows the same four-part recipe:
> 1. **Plain-English picture** — what problem it solves and how it works in real life.
> 2. **Tiny concrete example** — a few lines of JAyoTee or a quick visual diagram.
> 3. **Where it lives in JAyoTee** — exact files in `stdlib/` and `runtime/` (verified against **`v0.1.7`** — with any future **`v0.1.8+`** items clearly labeled so you always know what is live today versus on deck).
> 4. **Go deeper** — the original papers, specs, and textbooks we built on.

---

## The 30-Second Map: One Line of JAyoTee to Machine Code

When you run `jayotee build app.jyt -o app`, your readable source code travels through a clean assembly line. Each station has **one job** and hands a simpler, stricter structure to the next station:

```mermaid
flowchart TD
    SRC["1. Source Code (.jyt / .jytx)"] --> TOK["2. Tokenizer & Parser (JytTokens -> JytSyntaxTree)"]
    TOK --> AST["3. 67-Kind Core AST & Numeric Resolution (JytProgramResolution)"]
    AST --> HIR["4. Typed Tree HIR & Koka-Style Desugaring (JytHir + JytHirInference)"]
    HIR --> MIR["5. Sealed-Block MIR-SSA (JytMirSsa -> Facts -> Physical -> Liveness -> Ownership)"]
    MIR --> VER["6. Independent MIR Verifier (JytMirVerify)"]
    VER --> LLVM["7a. LLVM IR + opt -O3 + ThinLTO OS PAL (JytMirLlvm)"]
    VER --> TIER0["7b. Fast Dev Codegen (JytMirTier0 --dev --tier0)"]
    VER --> GPU["7c. GPU Kernel Codegen (JytGpuCodegen: Metal MSL / NVPTX / SPIR-V)"]
    VER --> MIRC["7d. Cold-Bootstrap C11 Seed Only (JytMirC -> seed/)"]
    LLVM --> BIN["Native ARM64 / x86_64 Machine Code + Runtime PAL"]
    TIER0 --> BIN
    GPU --> ACCEL["Apple Metal / NVIDIA CUDA GPU Execution"]
```

You can actually watch your own code move through every single stop on that assembly line:

```sh
jayotee phase admit app.jyt -o build/app.admitted.json
jayotee phase hir   build/app.admitted.json -o build/app.hir
jayotee phase mir   build/app.hir -o build/app.mir
jayotee phase llvm  build/app.mir -o build/app.ll
jayotee explain --ownership --regions --warn-boxed app.jyt
```

Now let's pop the hood on all **18 core concepts** powering that pipeline and runtime.

---

## 1. Lexing & Recursive-Descent Parsing → AST (Abstract Syntax Tree)

**Status:** Live in `v0.1.7`

### Plain-English picture
Computers don't read source code like sentences — to a CPU, `let total = price * count + tax` is just a flat row of 31 bytes. Turning text into meaning happens in two separate steps:

1. **Lexing (Tokenizing)** groups raw characters into labeled LEGO bricks: `LET`, `IDENT("total")`, `EQ`, `IDENT("price")`, `STAR`, `IDENT("count")`, `PLUS`, `IDENT("tax")`. Notice what the lexer *refuses* to do: it never guesses whether `-` means "subtract" or "negative number." It just hands over a `MINUS` brick with exact byte offsets.
2. **Parsing** snaps those LEGO bricks into a tree — an **Abstract Syntax Tree (AST)** — using operator precedence rules so `*` binds tighter than `+`. Instead of recursing wildly on every expression (which can blow the call stack on huge generated files), JAyoTee's parser uses iterative frames and only recurses on explicit nesting delimiters like `()`, `[]`, `{}`, or string interpolation.

### Tiny example

```jayotee
let total = price * count + tax
```

```mermaid
flowchart TD
    LET["LetBinding (total)"] --> ADD["BinaryOp (+)"]
    ADD --> MUL["BinaryOp (*)"]
    ADD --> TAX["Ident (tax)"]
    MUL --> PRICE["Ident (price)"]
    MUL --> COUNT["Ident (count)"]
```

### Where it lives in JAyoTee
- `stdlib/JytXFrontend.jyt` — lowers `.jytx` templates while preserving 1:1 source byte spans.
- `stdlib/JytTokens.jyt` & `stdlib/JytTokenBuffer.jyt` — character classes, keywords, heredocs, string interpolation, longest-match operators.
- `stdlib/JytSyntaxTree.jyt` & `stdlib/JytSyntaxBuffer.jyt` — parses immutable tokens into the **67-kind Core AST** (`compiler/generated/final_syntax/`), driven by the single operator table in `compiler/generated/JytOperatorTokens.jyt`.

### Go deeper
- Bob Nystrom, [*Crafting Interpreters*](https://craftinginterpreters.com/) (Chapters 4–6: Scanning, Representing Code, Parsing Expressions) — the clearest visual introduction to lexers and parsers ever written.
- Alfred V. Aho, Monica S. Lam, Ravi Sethi, and Jeffrey D. Ullman, *Compilers: Principles, Techniques, and Tools* (the "Dragon Book", 2nd ed., Chapters 3–4).
- Vaughan R. Pratt, [*Top Down Operator Precedence*](https://dl.acm.org/doi/10.1145/512927.512931) (POPL 1973) — the classic idea behind table-driven operator precedence.

---

## 2. Program Resolution & Module Closure (`JytProgramResolution`)

**Status:** Live in `v0.1.7`

### Plain-English picture
Imagine a conference with three people named "Alex" in three different rooms. Calling out *"Hey Alex!"* causes chaos. **Name resolution** walks through every file in your project (plus every `stdlib:` and `pkg:` import), computes the complete **module closure** (the exact set of files needed to build your program), checks every module's explicit `exposes` contract, and pins a permanent numeric badge `(unit_id, node_id)` onto every declaration and every reference.

From that moment forward, no downstream compiler pass ever guesses what a name means by comparing strings. Even if two modules both define `parse`, the compiler knows one is `(unit 3, node 14)` and the other is `(unit 9, node 41)`.

### Tiny example

```jayotee
import 'stdlib:Text'
import './billing.jyt'

program
  # Resolved to two distinct numeric (unit_id, node_id) targets — never string-matched later:
  let clean = Text.trim('  42  ')
  let invoice = Billing.format(clean)
  says invoice
end
```

### Where it lives in JAyoTee
- `stdlib/JytProgramResolution.jyt` — source admission, transitive import closure, `jyt.lock.json` / `jyt.native.json` resolution, and friendly entry-block diagnostics.
- `stdlib/JytNames.jyt` & `stdlib/JytResolutionAttachment.jyt` — lexical scoping, visibility checks, receiver/operator binding, and warning attachment.
- `stdlib/JytModuleCache.jyt` — stdlib-isolated `.jytmod` content-addressed module caches so two checkouts never step on each other.

### Go deeper
- Luca Cardelli, [*Program Fragments, Linking, and Modularization*](https://dl.acm.org/doi/10.1145/263699.263735) (POPL 1997) — foundational theory of separate compilation and module linking.
- Matthew Flatt, [*Composable and Compilable Macros*](https://www.cs.utah.edu/plt/publications/macromod.pdf) (ICFP 2002) — lexical scope and explicit module phase boundaries.

---

## 3. HIR (High-Level IR) & Koka-Style Desugaring

**Status:** Live in `v0.1.7`

### Plain-English picture
Humans love expressive syntax: `for` loops, `elsif` chains, `"Hello, #{name}!"` string interpolation, receiver-style calls like `items.map(...)`, `worker` / `actor` / `job` blocks, and `Result` error propagation. Optimizers *hate* having 40 different syntactic ways to say the same thing — every extra construct multiplies edge cases across every optimization pass.

**Desugaring** (a signature technique of Daan Leijen's **Koka** compiler) translates all that friendly surface sugar into a tiny, clean, explicitly typed **High-Level Intermediate Representation (HIR)** before the heavy optimizer ever wakes up. While building HIR, JAyoTee also runs **monotone worklist type inference** and **call-instance specialization** (`#TypeTuple` — knowing that `add(1, 2)` is `i64 -> i64 -> i64` while `add(1.5, 2.5)` is `f64 -> f64 -> f64`) without forcing you to write type annotations on every line.

### Tiny example

What you write:

```jayotee
let greeting = "Hello, #{name}!"
for item in items
  says item
end
```

What HIR lowers it into conceptually (before MIR):

```text
let greeting = concat("Hello, ", to_s(name), "!")
let __idx = 0
let __len = len(items)
while __idx < __len
  let item = items[__idx]
  says(item)
  set __idx = __idx + 1
end
```

One tiny core loop construct means bounds-check elimination, range proofs, and SIMD reductions work automatically for *every* loop style!

### Where it lives in JAyoTee
- `stdlib/JytHir.jyt`, `stdlib/JytHirExpressions.jyt`, `stdlib/JytHirStatements.jyt`, `stdlib/JytHirModules.jyt` — single-pass AST-to-HIR desugaring over dense integer indices.
- `stdlib/JytHirGraph.jyt` — structured typed HIR node graph.
- `stdlib/JytHirInference.jyt` & `stdlib/JytHirTypes.jyt` — monotone worklist type inference, `#TypeTuple` call-instance typing, and `Result<T>` payload tracking.

### Go deeper
- Daan Leijen, [*Koka: Programming with Row Polymorphic Effect Types*](https://arxiv.org/abs/1406.2061) (MSFP 2014) and [*Type Directed Compilation of Row-Typed Algebraic Effects*](https://www.microsoft.com/en-us/research/publication/type-directed-compilation-of-row-typed-algebraic-effects/) (POPL 2017).
- The [Koka Compiler](https://koka-lang.github.io/koka/doc/index.html) — an extraordinary real-world example of desugaring rich syntax into a small typed core.

---

## 4. MIR (Mid-Level IR) & SSA (Static Single Assignment Form)

**Status:** Live in `v0.1.7`

### Plain-English picture
Suppose a variable `x` gets reassigned three times inside a function. To prove whether `x` is always positive, or whether an array index is safe to skip bounds-checking, a naive compiler has to constantly ask: *"Wait — WHICH version of `x` are we talking about right here?"*

**SSA (Static Single Assignment)** enforces one golden rule: **every variable is assigned exactly once.** If your code updates `x`, the compiler gives each version a fresh name (`x0`, `x1`, `x2`). Where two `if/else` roads merge back together, the compiler drops in a **φ (`phi`) node** — a tiny traffic sign saying: *"If we arrived from the left road, `x2 = x0`; if we arrived from the right road, `x2 = x1`."*

Instead of computing slow dominance frontiers up front, JAyoTee uses **Braun-style single-pass sealed-block SSA** over closed integer opcodes (`JytIr` `OP_*` / `TERM_*` — zero string matching). On top of SSA, JAyoTee computes:
- **Integer interval facts (`JytMirFacts`, `JytIntRanges`)**: proves `[lo..hi]` ranges so integers stay in 63-bit unboxed `InlineInt` registers and loop bounds checks disappear.
- **Backward liveness (`JytMirLiveness`)**: pinpoints the exact instruction where every value is last read.
- **Physical ABI lowering (`JytMirPhysical`)**: selects raw machine layouts (`i64`, `f64`, 16-byte `JytStr`, flat arrays, scalar replacement / SROA, fused single-probe `Map` upserts).
- **Independent verification (`JytMirVerify`)**: re-checks every SSA, borrow, reference-count, region, and non-blocking actor (`L-ACT-37`) invariant before any backend is allowed to emit machine code.

### Tiny example

```jayotee
let x = 10
if fast_path
  set x = x + 5
end
return x
```

```mermaid
flowchart TD
    B0["Block 0: x0 = 10; branch fast_path"] -->|true| B1["Block 1: x1 = add x0, 5"]
    B0 -->|false| B2["Block 2: x2 = phi(B0: x0, B1: x1); return x2"]
    B1 --> B2
```

### Where it lives in JAyoTee
- `stdlib/JytIr.jyt` — closed integer opcodes (`OP_*`, `TERM_*`) and def/use graph primitives.
- `stdlib/JytMirLowering.jyt` & `stdlib/JytMirSsa.jyt` — Braun-style single-pass sealed-block SSA construction.
- `stdlib/JytMirFacts.jyt` & `stdlib/JytIntRanges.jyt` — interval proofs, escape summaries, Perceus uniqueness facts, region scopes.
- `stdlib/JytMirLiveness.jyt` — backward SSA liveness and owner-outlives-view propagation.
- `stdlib/JytMirPhysical.jyt` — physical carrier lowering, worker deduplication, SROA, fused `Map` upserts.
- `stdlib/JytMirVerify.jyt` & `stdlib/JytMirWarnings.jyt` — independent MIR verifier, `--warn-boxed`, and `[secret_equality]` lints.

### Go deeper
- Ron Cytron, Jeanne Ferrante, Barry K. Rosen, Mark N. Wegman, and F. Kenneth Zadeck, [*Efficiently Computing Static Single Assignment Form and the Control Dependence Graph*](https://dl.acm.org/doi/10.1145/115372.115320) (ACM TOPLAS 1991) — the foundational SSA paper.
- Matthias Braun, Sebastian Buchwald, Sebastian Hack, Roland Leißa, Christoph Mallon, and Andreas Zwinkau, [*Simple and Efficient Construction of Static Single Assignment Form*](https://link.springer.com/chapter/10.1007/978-3-642-37051-9_6) (CC 2013) — the exact algorithm behind `JytMirSsa.jyt`.
- Keith D. Cooper, Timothy J. Harvey, and Ken Kennedy, [*A Simple, Fast Dominance Algorithm*](https://www.cs.rice.edu/~keith/EMBED/dom.pdf) (2001).

---

## 5. Perceus Reference Counting, Reuse Analysis, FBIP, & COW

**Status:** Live in `v0.1.7` (including sound linear scoped-undo specialization!)

### Plain-English picture
JAyoTee values are **immutable**: updating a record or array conceptually produces a brand-new value, so you never suffer spooky action-at-a-distance bugs. Naively, immutability sounds slow — copying a 10,000-element array just to change one slot would be awful!

JAyoTee combines four interlocking ideas to give you **immutable safety at mutable C/Rust speed** — with **zero stop-the-world garbage collector pauses**:

1. **Copy-on-Write (COW):** Every heap container carries a reference count (`refs`). Before updating it, the runtime checks one integer: *"Am I the only owner (`refs == 1`)?"* If **yes**, mutate it in place! Nobody else can tell. If **no** (`refs > 1`), clone first so other owners never see the change.
2. **Perceus Precise Reference Counting:** Instead of waiting for a scope to exit, the compiler inserts drops at the **exact last use** of a variable. That makes `refs` drop to `1` right *before* the next update, unlocking in-place updates automatically!
3. **Reuse Analysis & FBIP (*Functional But In-Place*):** When a uniquely owned value dies right before a new value of the same size/shape is built, the compiler hands the dead memory slot directly to the constructor — zero `free`, zero `malloc`.
4. **Scoped-Undo Linear Specialization (`v0.1.6`):** In recursive algorithms (like backtracking / N-Queens), a caller keeps an array alive across multiple recursive calls, so plain COW would clone on every branch. When `JytMirLlvm` proves a recursive function only writes a single slot of a uniquely-owned flat array and never lets it escape, it mutates that slot in place, records `(dirty, saved_idx, saved_val)` on the stack, and restores the original value on return! Pure immutable semantics outside; zero-allocation in-place mutation inside.
5. **TSAN-Hardened Cross-Thread Sharing (`v0.1.6`):** Single-thread values use fast non-atomic reference counts; the moment a value crosses to another actor or thread, a sticky shared-atomic bit flips via acquire/release atomics so thread-local paths stay blazing fast while shared paths remain 100% data-race-free.

### Tiny example

```jayotee
# Looks 100% immutable — compiles to in-place array updates with zero cloning:
let a = [0, 0, 0, 0]
for i in 0..<4
  set a = a.put(i, i * 10)    # 'a' is uniquely owned & dead after put -> mutates in place!
end
```

### Where it lives in JAyoTee
- `stdlib/JytMirOwnership.jyt` & `stdlib/JytMirFacts.jyt` — borrow selection, last-use drops, Perceus reuse plans.
- `stdlib/JytMirLlvm.jyt` & `runtime/jyt_rt_containers.c` — COW paths + `v0.1.6` linear scoped-undo helpers (`jyt_mir_rt_inplace_set_{i64,f64,bool}`, `jyt_mir_rt_inplace_restore_{i64,f64,bool}`).
- `runtime/jyt_rt_alloc.c` — thread-local vs atomic shared RC transitions (`jyt_value_prepare_global_share`, `JYT_RC_ASSERT=1`).

### Go deeper
- Alex Reinking, Ningning Xie, Leonardo de Moura, and Daan Leijen, [*Perceus: Garbage Free Reference Counting with Reuse*](https://www.microsoft.com/en-us/research/publication/perceus-garbage-free-reference-counting-with-reuse/) (PLDI 2021).
- Anton Lorenzen, Daan Leijen, and Wouter Swierstra, [*FP²: Fully in-Place Functional Programming*](https://www.microsoft.com/en-us/research/publication/fp2-fully-in-place-functional-programming/) (ICFP 2023) — formalizing FBIP.
- Sebastian Ullrich and Leonardo de Moura, [*Counting Immutable Beans: Reference Counting Optimized for Purely Functional Programming*](https://arxiv.org/abs/1908.05647) (IFL 2019, Lean 4).

---

## 6. Memory Regions, Slabs & Ownership Placement (Goose-Informed Regions)

**Status:** Live in `v0.1.7`

### Plain-English picture
Imagine a restaurant serving a table of six. You could hire a busser to track every single crumb, napkin, and olive pit individually — or you can spread a **paper tablecloth** (`a region`) over the table, let everyone drop plates onto it with a single pointer-bump, and roll up the entire tablecloth in one instant when the table stands up.

When JAyoTee's escape analysis (`JytMirFacts` + `JytMirOwnership`) proves that a whole temporary graph (like a parsed JSON document, an HTTP response, or a tree built inside one loop iteration) never escapes its lexical scope, it wraps that scope in `jyt_region_push()` / `jyt_region_pop()`:
- Allocations inside the scope become a **2-instruction bump-pointer** inside a thread-local `JytArenaSlab`.
- Even if a value *were* mistakenly kept alive longer, each slab tracks a `live` object count — so a slab is **never** recycled until the region is closed *and* every object inside it has dropped to zero references. A conservative or missed fact can only cost speed, never cause a use-after-free!
- Outside regions, small heap objects come from a **27-class thread-local slab allocator** (`runtime/jyt_rt_alloc.c`) with zero global lock contention, and actor fibers automatically save/restore their active region across suspensions (`jyt_region_fiber_save` / `jyt_region_fiber_restore`).

### Tiny example

```text
Scope opens:   jyt_region_push()             --> activates thread-local JytArenaSlab
Allocations:   ptr = slab.used; slab.used += N  --> O(1) bump pointer (no malloc!)
Scope closes:  jyt_region_pop()              --> live == 0? recycle entire slab at once!
```

Run `jayotee explain --ownership --regions app.jyt` on any program to see which bindings stay in a region, get scalar-replaced, or reuse memory in place.

### Where it lives in JAyoTee
- `runtime/jyt_rt_alloc.c` & `runtime/jyt_runtime.h` — `JytArenaSlab`, `jyt_region_push`, `jyt_region_pop`, `jyt_region_mark_zero_rc`, `jyt_region_fiber_save`/`restore`, and the 27-class small-object slab allocator.
- `stdlib/JytMirFacts.jyt` & `stdlib/JytMirOwnership.jyt` — F1–F4 freshness, escape, region-scope, and uniqueness dataflow facts (informed by Goose ownership placement and Tofte–Talpin regions).
- See also [Regions and Perceus reuse](developers/regions-and-reuse.md) for the complete soundness proof.

### Go deeper
- Mads Tofte and Jean-Pierre Talpin, [*Region-Based Memory Management*](https://www.sciencedirect.com/science/article/pii/S0890540196926139) (Information and Computation, 1997).
- David Gay and Alex Aiken, [*Memory Management with Explicit Regions*](https://dl.acm.org/doi/10.1145/277650.277748) (PLDI 1998).
- Dan Grossman, Greg Morrisett, Trevor Jim, Michael Hicks, Yanling Wang, and James Cheney, [*Region-Based Memory Management in Cyclone*](https://dl.acm.org/doi/10.1145/512529.512563) (PLDI 2002).
- Jeff Bonwick, [*The Slab Allocator: An Object-Caching Kernel Memory Allocator*](https://www.usenix.org/legacy/publications/library/proceedings/bos94/bonwick.html) (USENIX 1994).

---

## 7. German Strings (Umbra-Style Inline Short Strings + Prefix Comparison)

**Status:** Live in `v0.1.7`

### Plain-English picture
Most strings in real programs — JSON keys like `"id"`, `"name"`, `"status"`, ISO dates, short codes — are **12 bytes or shorter**. Putting every tiny string on the heap wastes an allocation, a pointer chase, and a CPU cache miss just to read four characters.

**German Strings** (popularized by Thomas Neumann & Michael Freitag's **Umbra** database at TU Munich) pack every string into **one fixed 16-byte value** — fitting neatly into **two 64-bit CPU registers**:

- **Short string (`length <= 12`):** Store the length plus all 12 bytes *directly inside the 16-byte value* (zero-padded). Zero heap allocation! Checking if two short strings are equal is just comparing two 64-bit registers!
- **Long string (`length > 12`):** Store the length, a **4-byte inline prefix** (the first 4 characters of the string!), and an 8-byte pointer to the full bytes. Why copy the first 4 bytes into the header? Because 99% of string inequalities fail in the first 4 bytes — the CPU compares `[length | first 4 bytes]` in **one 64-bit integer instruction** and says *"Nope, not equal!"* without ever touching RAM at the pointer target!

### Bit-level layout in JAyoTee (`JytStr` — exactly 16 bytes)

```text
Short string (length <= 12):  ZERO heap allocation
+-------------------+---------------------------------------------------+
|  u32 length (4B)  |   12 bytes inline (zero-filled after last byte)   |
+-------------------+---------------------------------------------------+

Long string (length > 12):    4-byte inline prefix + tagged 8-byte pointer
+-------------------+-------------------+-------------------------------+
|  u32 length (4B)  | 4-byte prefix (4B)| 64-bit ptr | (class << 54)    |
+-------------------+-------------------+-------------------------------+
                                          └── bits 54–55: OWNED / STATIC / BORROWED
                                              (above 52-bit addresses, below Android Arm TBI/MTE top byte!)
```

### Where it lives in JAyoTee
- `runtime/jyt_str.h` & `runtime/jyt_str.c` — exact 16-byte `JytStr` representation (`JYT_STR_INLINE_MAX = 12`), 32-byte refcounted `JytStrSdsHeader`, immortal string literals, and zero-copy `BORROWED` slices.
- `runtime/jyt_rt_strings.c` — string runtime helpers.
- `stdlib/JytMirPhysical.jyt` — lowers `String` values to unboxed `String16` register carriers.

### Go deeper
- Thomas Neumann and Michael Freitag, [*Umbra: A Disk-Based System with In-Memory Performance*](https://db.in.tum.de/~freitag/papers/p29-neumann-cidr20.pdf) (CIDR 2020) — introduced German Strings.
- Apache Arrow Specification: [*Variable-size Binary View Layout (`StringView`)*](https://arrow.apache.org/docs/format/Columnar.html#variable-size-binary-view-layout) — the same 16-byte length + 4-byte prefix design adopted across modern data engines.

---

## 8. Shaped Records, Hidden Classes & Inline Caches (ICs)

**Status:** Live in `v0.1.7` (ThinLTO C fast-path borrow IC + zero-boxing record-array field ICs!)

### Plain-English picture
In a dynamic hash-map object, writing `user.email` hashes the string `"email"`, probes a hash table, checks for collisions, and pulls out the value — every single time the line runs.

Instead, JAyoTee notices that almost all records created at the same spot have the exact same keys in the exact same order (for example `{id, name, email}`). Those records share a single **Shape** (also called a **Hidden Class** or **Map** in Self/V8): a compact blueprint saying *"shape #42 always puts `id` in slot 0, `name` in slot 1, and `email` in slot 2."* Each record then stores just a flat C array of values plus its integer `shape_id`.

Now add an **Inline Cache (IC)**: right next to the `user.email` call site, the compiler reserves one 64-bit atomic sticky note storing `(last_seen_shape_id, slot_index)`. Next time that line runs:
1. Load the sticky note (`atomic_load_relaxed`).
2. Does `obj->shape_id` match the sticky note?
3. **YES (the 99.9% case):** Return `&values[slot]` directly — **5 CPU instructions, zero hashing, zero string comparisons!**
4. **NO (cold slow path):** Marked `__attribute__((noinline))` so it stays out of the instruction cache, resolves the slot, and updates the sticky note.

### Tiny example

```jayotee
# Every User record shares one shape_id (say, #42):
#   slot 0 -> name, slot 1 -> score
fn top_score(users)
  let best = 0
  for u in users
    if u.score > best       # IC checks (u.shape_id == 42) -> loads values[1] directly!
      set best = u.score
    end
  end
  return best
end
```

### Where it lives in JAyoTee
- `runtime/jyt_rt_containers.c` — shaped record layout (`JytJsonObject`, `shape_id`, `jyt_json_shaped_values`), the C fast-path borrow IC (`jyt_llvm_field_borrow_flat_ic_into` + `noinline` slow path `jyt_llvm_field_borrow_flat_ic_slow`), and the `v0.1.7` zero-boxing record-array field ICs (`jyt_llvm_array_borrow_record_field_ic_into`, `jyt_llvm_array_get_record_field_i64_ic`; see [Concept 16](#16-flat-unboxed-record-arrays-jyt_array_repr_record-aos-value-types)).
- `stdlib/JytMirLlvm.jyt` — emits per-site atomic IC globals and calls the fast path so LLVM ThinLTO inlines those 5 instructions directly into the compiled loop.

### Go deeper
- Craig Chambers, David Ungar, and Elgin Lee, [*An Efficient Implementation of SELF, a Dynamically-Typed Object-Oriented Language Based on Prototypes*](https://dl.acm.org/doi/10.1145/74877.74884) (OOPSLA 1989) — invented hidden classes ("maps").
- Urs Hölzle, Craig Chambers, and David Ungar, [*Optimizing Dynamically-Typed Object-Oriented Languages With Polymorphic Inline Caches*](https://link.springer.com/chapter/10.1007/BFb0057013) (ECOOP 1991).
- Mathias Bynens / V8 Team, [*JavaScript Engine Fundamentals: Shapes and Inline Caches*](https://mathiasbynens.be/notes/shapes-ics) — one of the best visual walkthroughs ever written.

---

## 9. LLVM IR, Optimization Passes (`-O3`), & ThinLTO

**Status:** Live in `v0.1.7`

### Plain-English picture
Writing a world-class machine-code generator for ARM64, x86_64, macOS, Linux, Windows, iOS, and Android from scratch takes decades. Instead, once JAyoTee's own MIR verifier finishes checking safety, ownership, and types, `JytMirLlvm` emits **LLVM IR** (`.ll`) — a clean, typed, portable assembly language annotated with `!alias.scope` / `!noalias` (memory aliasing), `!prof` (branch weights), `!llvm.loop` (loop optimization hints), `alwaysinline`, and `musttail`.

Then **LLVM** takes over:
1. **`opt -O3`** runs decades of battle-tested optimizations: inlining, loop vectorization (NEON / AVX), constant folding, dead-code elimination, and tail-call elimination (`musttail`).
2. **`llc`** lowers the optimized IR into native ARM64 or x86_64 machine code.
3. **`lld`** links your executable hermetically (bundled inside the slim SDK — no system `clang` required!).

**So what is ThinLTO, and why is it a superpower for JAyoTee?**
Normally, a compiler optimizes your `.jyt` code in Room A and compiles the C runtime (`runtime/jyt_rt_containers.c`, etc.) separately in Room B. Because Room A can't see inside Room B, every call to a tiny runtime helper (like our 5-instruction shaped-record IC!) pays a full function-call boundary. Full Link-Time Optimization (LTO) fixes this by merging *everything* into one giant room, which eats RAM and slows builds to a crawl.

**ThinLTO** gives you the best of both worlds: JAyoTee pre-compiles its C runtime members with `-flto=thin` into a cached bitcode archive (`libjyt_rt_thinlto.a`) containing tiny cross-module summaries. At link time, `lld` imports *only* the hot C helper bodies (like `jyt_llvm_field_borrow_flat_ic_into`) straight into your compiled JAyoTee loops in parallel — unlocking full cross-language inlining in milliseconds!

And when you just want an instant edit-compile-run loop during development, `jayotee build --dev --tier0` skips LLVM `-O3` altogether and emits native Mach-O/ELF code straight from pure JAyoTee (`JytMirTier0.jyt`).

### Where it lives in JAyoTee
- `stdlib/JytMirLlvm.jyt` — deterministic LLVM IR encoder (`!alias.scope`/`!noalias`, `!prof`, `!llvm.loop`, `alwaysinline`, `musttail`).
- `stdlib/JytMirTier0.jyt` — pure-JAyoTee Tier-0 native dev backend.
- `Makefile` & `runtime/jyt_rt_member_*.c` — builds `libjyt_rt_thinlto.a` with `-flto=thin`.
- `tools/jyt_codegen_sdk.jyt` — packages hermetic `opt`, `llc`, and `lld` into the zero-dependency slim SDK.

### Go deeper
- Chris Lattner and Vikram Adve, [*LLVM: A Compilation Framework for Lifelong Program Analysis & Transformation*](https://llvm.org/pubs/2004-01-30-CGO-LLVM.html) (CGO 2004).
- [*LLVM Language Reference Manual*](https://llvm.org/docs/LangRef.html) (`!alias.scope`, `!noalias`, `!prof`, `!llvm.loop`, `musttail`, `alwaysinline`).
- Teresa Johnson, Mehdi Amini, and Xinliang David Li, [*ThinLTO: Scalable and Incremental LTO*](https://dl.acm.org/doi/10.1109/CGO.2017.7863733) (CGO 2017).

---

## 10. Cold-Bootstrap Self-Hosting & Stage-2 == Stage-3 Fixpoint Verification

**Status:** Live in `v0.1.7`

### Plain-English picture
JAyoTee's compiler is written in **JAyoTee itself** (`stdlib/Jyt*.jyt` + `tools/jyt_selfc_pipeline.jyt`). Wait — if the compiler is written in JAyoTee, how do you compile it on a brand-new computer that doesn't already have JAyoTee installed? That's the classic **chicken-and-egg bootstrap problem**!

And there's a second, deeper problem Ken Thompson famously warned about in *Reflections on Trusting Trust* (1984): how do you prove a pre-built compiler binary hasn't drifted from its source code (or hidden a secret backdoor)?

JAyoTee solves both cleanly with a **3-Stage Cold Bootstrap & Fixpoint Proof**:

```mermaid
flowchart LR
    SEED["Stage 0: Portable C11 Seed (seed/*.c.tar.xz + bootstrap.c)"] -->|C11 compiler| S1["Stage 1 Compiler"]
    S1 -->|"compiles stdlib/Jyt*.jyt via LLVM"| S2["Stage 2 Compiler"]
    S2 -->|"compiles exact same source again"| S3["Stage 3 Compiler"]
    S2 -.->|"SHA-256 byte-for-byte equal!"| CHECK["Fixpoint Verified: Stage 2 == Stage 3"]
    S3 -.-> CHECK
```

1. **Stage 0 → Stage 1:** An ordinary system C11 compiler decompresses and compiles our committed portable C11 seed (`bootstrap.c` + `seed/jyt_selfc_pipeline.c.tar.xz` + `seed/jyt_resolve.c.tar.xz`, emitted by `stdlib/JytMirC.jyt` and verified by `seed/SHA256SUMS`). That gives you a working **Stage 1** compiler from cold metal with zero pre-installed JAyoTee binary.
2. **Stage 1 → Stage 2:** Stage 1 compiles the pure-JAyoTee compiler source through LLVM to produce **Stage 2**.
3. **Stage 2 → Stage 3:** Stage 2 compiles the *exact same* compiler source again to produce **Stage 3**.
4. **Fixpoint Proof:** If **Stage 2 and Stage 3 are byte-for-byte identical**, you have mathematical proof that the compiler is deterministic, self-consistent, and independent of the C seed that woke it up!

### Where it lives in JAyoTee
- `bootstrap.c` & `runtime/jyt_xz_boot.h` — minimal C11 cold-bootstrap driver.
- `stdlib/JytMirC.jyt` — deterministic C11 encoder used exclusively to refresh `seed/`.
- `seed/manifest.json`, `seed/SHA256SUMS`, `seed/jyt_selfc_pipeline.c.tar.xz`, `seed/jyt_resolve.c.tar.xz`.
- `tools/jyt_selfc_pipeline.jyt` & `Makefile` — full Stage 1 / Stage 2 / Stage 3 fixpoint build targets.

### Go deeper
- Ken Thompson, [*Reflections on Trusting Trust*](https://www.cs.cmu.edu/~rdriley/487/papers/Thompson_1984_ReflectionsonTrustingTrust.pdf) (ACM Turing Award Lecture, 1984).
- David A. Wheeler, [*Fully Countering Trusting Trust through Diverse Double-Compiling (DDC)*](https://dwheeler.com/trusting-trust/) (PhD Dissertation, 2009).
- [*Reproducible Builds*](https://reproducible-builds.org/) — modern deterministic compiler verification practices.

---

## 11. Actor Model, Isolated Mailboxes, Single-Writer SQLite & Synchronous Group Commit (`JytRailsWriter`)

**Status:** Core Actors/Workers/Jobs live in `v0.1.7`; `JytRailsWriter` pattern live in ecosystem package `pkg:jyt_rails` (over `pkg:jyt_sqlite3`)

### Plain-English picture
Sharing mutable memory across threads with mutex locks is like putting 20 chefs in one tiny kitchen with a single knife — you spend half your life deadlocked or hunting heisenbugs.

**The Actor Model** (Carl Hewitt, 1973; battle-tested for decades in Erlang/OTP) flips the script:
- Every **actor** is an isolated specialist with its own private state and a **bounded mailbox** (an inbox queue).
- Actors communicate *only* by sending immutable messages (which JAyoTee moves with **zero-copy last-use transfer** when the sender no longer needs the value!).
- Each actor processes **one message turn at a time** on a demand-paged 512 KB virtual fiber stack with a hardware guard page. If an actor crashes, links, monitors, and supervisors catch it cleanly instead of corrupting another actor's state.
- For stateless parallel fan-out, JAyoTee adds **stateless `workers`** and runtime-managed **`Jobs`** (bounded queues, retries, cancellation, receipts, CoDel adaptive scaling, and durable WAL/quorum replay in `JobsCluster`).

**How this unlocks blazing-fast SQLite (`JytRailsWriter`):**
SQLite in **WAL (Write-Ahead Log)** mode allows unlimited concurrent readers, but only **one writer at a time**. In traditional multithreaded web apps, 20 simultaneous HTTP writes slam into `SQLITE_BUSY` errors or pay 20 separate disk `fsync` stalls.

Using JAyoTee's Actor Model + Native ABI v2, the ecosystem package `pkg:jyt_rails` (`JytRailsWriter`, layered on `pkg:jyt_sqlite3`) puts **one dedicated Writer Actor** in charge of the SQLite write connection:

```mermaid
flowchart LR
    R1["Web Request 1"] --> MB["Writer Actor Mailbox"]
    R2["Web Request 2"] --> MB
    R3["Web Request 3"] --> MB
    MB -->|"drains batch into ONE transaction"| W["JytRailsWriter Actor"]
    W -->|"single fsync (Group Commit)"| WAL["SQLite WAL File"]
    W -->|"replies to all 3 callers"| R1
    CP["Checkpointer Actor"] -.->|"passive checkpoint"| WAL
```

When 20 web requests send write messages during the same millisecond, `JytRailsWriter` sweeps all waiting writes from its mailbox into **one single `BEGIN ... COMMIT` transaction** (**Synchronous Group Commit**) — paying **one disk `fsync` for 20 callers**, eliminating `SQLITE_BUSY` contention, and letting a separate checkpointer actor run non-blocking passive WAL checkpoints on the side!

### Where it lives in JAyoTee
- **Core (`v0.1.7`):** `stdlib/Actor.jyt`, `stdlib/Jobs.jyt`, `stdlib/JobsCluster.jyt`, `runtime/jyt_rt_actors.c`, `runtime/jyt_rt_workers_jobs.c`, `runtime/jyt_native_abi.h`, `runtime/pal_ffi.c`.
- **Ecosystem (`pkg:jyt_rails` + `pkg:jyt_sqlite3`):** `JytRailsWriter` (`writer.jyt` / `database.jyt`), built strictly over core Actors and Native ABI v2 (see [Database integration foundations](developers/databases.md)).

### Go deeper
- Carl Hewitt, Peter Bishop, and Richard Steiger, [*A Universal Modular ACTOR Formalism for Artificial Intelligence*](https://ijcai.org/Proceedings/73/Papers/027B.pdf) (IJCAI 1973).
- Joe Armstrong, [*Making reliable distributed systems in the presence of software errors*](https://erlang.org/download/armstrong_thesis_2003.pdf) (PhD Thesis, Erlang/OTP, 2003).
- SQLite Documentation: [*Write-Ahead Logging (WAL)*](https://www.sqlite.org/wal.html).
- Jim Gray and Andreas Reuter, *Transaction Processing: Concepts and Techniques* (Section on Group Commit).

---

## 12. Evented Non-Blocking I/O (`kqueue`, `epoll`, `io_uring`, `IOCP`) & `AF_UNIX` Local Sockets

**Status:** Live in `v0.1.7`

### Plain-English picture
If a web server spawns one OS thread per open TCP connection, 50,000 idle browser tabs chew through gigabytes of stack RAM and thrash the CPU scheduler.

**Evented non-blocking I/O** assigns one lean event loop per CPU core (**thread-per-core, shared-nothing**). Instead of blocking a thread while waiting for network bytes, the OS kernel hands the loop a live notification list of *only* the sockets that actually have data ready — and our shared actor netpoller parks waiting actor fibers cleanly so worker threads stay 100% busy doing useful work:

| Platform | Kernel Mechanism in JAyoTee | How It Works |
|---|---|---|
| **macOS / BSD** | `kqueue` (`EVFILT_READ` / `EV_ONESHOT`) | Batched changelists register & harvest hundreds of socket events in one syscall. |
| **Linux (classic)** | `epoll` (`epoll_wait` + `eventfd`) | `O(1)` readiness queue per core with zero linear `fd_set` scanning. |
| **Linux (modern)** | `io_uring` (`io_uring_enter`) | Shared memory Submission & Completion Rings between user space and kernel — batches `accept`, `recv`, and `send` into **one syscall per batch**! |
| **Windows** | `IOCP` (`GetQueuedCompletionStatus`) | Proactor completion ports delivering finished overlapped I/O directly to worker threads. |

**And why `AF_UNIX` local sockets?**
When a reverse proxy (like Nginx/Caddy) talks to a JAyoTee web server on the *same machine*, sending packets over `127.0.0.1` still drags every byte through the full TCP/IP checksum, routing, and port-table stack. An **`AF_UNIX`** domain socket (`unix:///tmp/app.sock`) is a direct in-kernel byte pipe — skipping TCP/IP completely and unlocking multi-million-request-per-second local throughput (paired with zero-`memmove` HTTP/1.1 pipeline draining and 16 KiB coalesced writes).

### Where it lives in JAyoTee
- `runtime/jyt_rt_actors.c` — global shared actor netpoller (`kqueue` / `epoll` / Windows `WSAPoll`+IOCP).
- `runtime/pal_web.c` & `runtime/jyt_runtime_web_shard_loop.inc` — thread-per-core shared-nothing `kqueue`/`epoll` HTTP/1.1 shards + first-class `AF_UNIX` (`unix://`) listeners.
- `runtime/jyt_runtime_web_uring.inc` — Linux `io_uring` batched submission/completion ring engine.
- `runtime/jyt_windows_iocp.c` — Windows IOCP completion loop.
- `stdlib/Web.jyt` — pure-JAyoTee HTTP routing and single-pass `:param` matching on top of the OS PAL.

### Go deeper
- Dan Kegel, [*The C10K Problem*](http://www.kegel.com/c10k.html) (1999) — the essay that launched modern evented servers.
- Jonathan Lemon, [*Kqueue: A Generic and Scalable Event Notification Facility*](https://www.usenix.org/legacy/event/usenix01/freenix01/full_papers/lemon/lemon.pdf) (USENIX 2001).
- Jens Axboe, [*Efficient IO with `io_uring`*](https://kernel.dk/io_uring.pdf) (2019).
- Microsoft Docs: [*I/O Completion Ports (IOCP)*](https://learn.microsoft.com/en-us/windows/win32/fileio/i-o-completion-ports) and Linux man pages [`epoll(7)`](https://man7.org/linux/man-pages/man7/epoll.7.html) & [`unix(7)`](https://man7.org/linux/man-pages/man7/unix.7.html).

---

## 13. Heterogeneous Compute (AMX / Accelerate / OpenBLAS, Metal MPS, CUDA / cuBLAS) & How JAyoTee Relates to Mojo & MLIR

**Status:** Live in `v0.1.7` (with lazy CPU-only GPU probe deferral!)

### Plain-English picture
Launching work on a GPU isn't free — encoding a Metal or CUDA command buffer costs microseconds of overhead, and even *initializing* Metal or CUDA at process startup wastes milliseconds if your program only runs CPU math. Multiplying two tiny `16×16` matrices on a GPU is actually *slower* than running them on Apple Silicon's built-in **AMX** matrix coprocessor (via Accelerate) or CPU **OpenBLAS**. Conversely, multiplying two `2048×2048` matrices on a GPU is orders of magnitude faster!

JAyoTee (`v0.1.7`) ships **one unified, deterministic, roofline-calibrated device policy** (`jyt_tensor_policy_choose` in `runtime/pal_tensor_policy.inc`) with **lazy CPU/GPU backend initialization** (`jyt_tensor_cpu_backends_ensure` / `jyt_tensor_backends_ensure_for_dev` in `runtime/pal_tensor.c`):
- **Calibrated lazily and deterministically:** CPU-only workloads initialize only CPU/BLAS capabilities and never probe Metal or CUDA; GPU discovery runs once on demand for GPU-eligible shapes/devices.
- **100% deterministic:** zero flaky warm-up counters or hidden flips. Small/memory-bound ops stay on CPU; large compute-bound ops dispatch automatically to Metal or CUDA.
- **Fail-loud explicit control:** asking explicitly for `Device.gpu()` with an unsupported dtype (like `f64` on Metal) fails loudly instead of silently downcasting your precision behind your back.
- **Compiler-native `@gpu kernel fn`:** `stdlib/JytGpuCodegen.jyt` verifies GPU legality at compile time and compiles annotated JAyoTee kernels directly into **Metal Shading Language (MSL)**, **NVPTX** (NVIDIA), **AMDGCN**, and **SPIR-V**.

### Honest Comparison: What are Mojo & MLIR, and How Does JAyoTee Relate?

Developers often ask: *"Does JAyoTee use MLIR like Mojo?"* Here is the straight, honest answer:

- **What MLIR is** (Chris Lattner et al., CGO 2021): **Multi-Level Intermediate Representation** is an LLVM umbrella framework that lets compiler authors define stacks of composable "dialects" (`linalg` → `affine` → `scf` → `gpu` → `llvm`) so high-level math lowers gradually all the way to silicon.
- **What Mojo is** (Modular): a Python-family systems/AI language built directly *on top of* MLIR and LLVM, bringing value semantics, ownership/borrowing, and compile-time metaprogramming to CPUs and GPUs.

| Idea | Mojo + MLIR | JAyoTee (`v0.1.7`) |
|---|---|---|
| **Progressive multi-level lowering** | Extensible C++ MLIR dialects → LLVM | Clean, self-hosted 4-level stack: **Core AST → Typed HIR → SSA MIR → LLVM IR / GPU targets** |
| **Memory model** | Value semantics + ownership/borrowing (no GC) | Immutable values + Perceus RC/reuse + regions + borrowing (no GC) |
| **Heterogeneous CPU/GPU compute** | MLIR GPU dialects + MAX runtime | Roofline `auto` dispatch (Accelerate AMX / OpenBLAS / Metal MPS / CUDA cuBLAS) + compiler-native `@gpu kernel fn` |
| **Compiler footprint & self-hosting** | Depends on full C++ MLIR + LLVM stack | **100% self-hosted in JAyoTee**; targets standard LLVM IR (`opt`/`llc`/`lld`) + GPU targets directly — **zero MLIR C++ dependency**, keeping the compiler small, auditable, and shippable in a tiny slim SDK! |

In short: JAyoTee borrows the **architectural wisdom** of multi-level IRs and Mojo-style ownership + heterogeneous compute, while intentionally skipping MLIR's multi-million-line C++ complexity so the entire compiler stays self-hosted and crystal clear.

### Where it lives in JAyoTee
- `runtime/pal_tensor_policy.inc` — single capability-calibrated deterministic roofline policy (`jyt_tensor_policy_choose`).
- `runtime/pal_tensor.c`, `runtime/pal_tensor_api.inc`, `runtime/pal_tensor_matmul.inc`, `runtime/pal_tensor_ops.inc`, `runtime/pal_tensor_graph.inc`, `runtime/pal_tensor_metal_cuda.inc` — Accelerate AMX, OpenBLAS, Metal MPS, fused Metal/CUDA graphs, and row-wise reductions (`argmax_rows`, `top_k_rows`).
- `stdlib/JytGpuCodegen.jyt`, `stdlib/Gpu.jyt`, `runtime/pal_gpu_kernel.c` — compile-time GPU legality verifier and MSL / NVPTX / AMDGCN / SPIR-V emitter.
- `stdlib/Tensor.jyt` & `stdlib/Matrix.jyt` — user-facing APIs.

### Go deeper
- Chris Lattner, Mehdi Amini, Uday Bondhugula, Albert Cohen, Andy Davis, Jacques Pienaar, River Riddle, Tatiana Shpeisman, Nicolas Vasilache, and Oleksandr Zinenko, [*MLIR: Scaling Compiler Infrastructure for Domain Specific Computation*](https://arxiv.org/abs/2002.11054) (CGO 2021).
- Samuel Williams, Andrew Waterman, and David Patterson, [*Roofline: An Insightful Visual Performance Model for Multicore Architectures*](https://dl.acm.org/doi/10.1145/1498765.1498785) (CACM 2009).
- Modular, [*Mojo Language Documentation*](https://docs.modular.com/mojo/).
- Apple Developer Docs: [*Accelerate / BLAS*](https://developer.apple.com/documentation/accelerate) & [*Metal Performance Shaders*](https://developer.apple.com/documentation/metalperformanceshaders); NVIDIA [*CUDA* & *cuBLAS*](https://docs.nvidia.com/cuda/cublas/).

---

## 14. Modern & Post-Quantum Cryptography (`AES-256-GCM`, `ML-KEM`, `ML-DSA`, Hybrid `X25519MLKEM768`)

**Status:** `AES-256-GCM`, `Argon2id`/`scrypt`/`PBKDF2`, `SHA-256`, `Secret`, and provider-delegated TLS (including OpenSSL 3.5+ hybrid TLS 1.3) **live in `v0.1.7`**; first-class `ML-KEM` / `ML-DSA` `stdlib:Crypto` APIs **planned for `v0.1.8+`**

### Plain-English picture
Modern internet security relies on two families of math:
1. **Symmetric AEAD encryption (`AES-256-GCM`):** Locks data with a shared 256-bit key, a fresh 96-bit nonce, and a tamper-evident 128-bit authentication tag bound to **Additional Authenticated Data (AAD)** (like a record ID or version number so an attacker can't silently swap ciphertexts between rows). AES-256 already holds up strongly against quantum attacks (Grover's algorithm only halves effective bit strength to 128 bits).
2. **Public-key key exchange & signatures (where quantum computers break the old locks!):** Classical RSA and elliptic-curve cryptography (`X25519`, `ECDSA`) would be broken by a future fault-tolerant quantum computer running **Shor's algorithm** — and adversaries can already record encrypted traffic today to decrypt later (*"Harvest Now, Decrypt Later"*).

NIST standardized two lattice-based replacements in August 2024:
- **`ML-KEM` (FIPS 203, formerly Kyber):** Quantum-resistant **Key Encapsulation Mechanism** (establishing a shared secret over an untrusted network).
- **`ML-DSA` (FIPS 204, formerly Dilithium):** Quantum-resistant **Digital Signature Algorithm** (proving software packages, tokens, or messages came from the real author).
- **Hybrid `X25519MLKEM768`:** Combines classic `X25519` *and* post-quantum `ML-KEM-768` together in one TLS 1.3 handshake — like putting *two* different deadbolts on the door so an attacker has to break both!

### What is live in `v0.1.7` vs on deck
- **Live in `v0.1.7`:**
  - `stdlib:Crypto` (`stdlib/Crypto.jyt`, `runtime/pal_crypto.c`) provides **AES-256-GCM AEAD** (`Crypto.encrypt` / `Crypto.decrypt`), **SHA-256**, **Argon2id** (via OpenSSL 3.2+ dynamic `dlopen`), **scrypt**, **PBKDF2**, **CSPRNG** (`Crypto.random_bytes`), and constant-time comparison (`Crypto.constant_time_equal?`).
  - `stdlib:Secret` redacts sensitive values automatically in logs/JSON and triggers the compiler's `[secret_equality]` warning if you ever accidentally compare secrets with `==`.
  - `stdlib:Tls` (`runtime/pal_net_tls.c`, `runtime/jyt_openssl_abi.h`) delegates dynamically to the host TLS stack (OpenSSL 3 via zero-header `dlopen`, Apple `Network.framework`, or Windows Schannel) — so on systems running OpenSSL 3.5+ or modern OS TLS stacks, TLS 1.3 automatically negotiates hybrid **`X25519MLKEM768`** key exchange with zero recompilation.
- **Planned for `v0.1.8+`:** Direct `stdlib:Crypto` / EVP APIs for **`ML-KEM` (FIPS 203)** encapsulation and **`ML-DSA` (FIPS 204)** signing/verification so packages and apps can sign artifacts and seal envelopes natively with post-quantum primitives.

### Go deeper
- NIST FIPS 203: [*Module-Lattice-Based Key-Encapsulation Mechanism Standard (ML-KEM)*](https://csrc.nist.gov/pubs/fips/203/final) (Aug 2024).
- NIST FIPS 204: [*Module-Lattice-Based Digital Signature Standard (ML-DSA)*](https://csrc.nist.gov/pubs/fips/204/final) (Aug 2024).
- IETF TLS WG: [*Hybrid Key Exchange in TLS 1.3 (`X25519MLKEM768`)*](https://datatracker.ietf.org/doc/draft-ietf-tls-ecdhe-mlkem/).
- NIST SP 800-38D: [*Recommendation for Block Cipher Modes of Operation: Galois/Counter Mode (GCM)*](https://csrc.nist.gov/pubs/sp/800/38/d/final).
- RFC 9106: [*Argon2 Memory-Hard Function for Password Hashing and Proof-of-Work Applications*](https://www.rfc-editor.org/rfc/rfc9106).

---

## 15. Unboxed Multi-Return `Result` (Register-Returned `{ ok, payload }`)

**Status:** **LIVE in `v0.1.7`!**

### Plain-English picture
Clean error handling in JAyoTee uses `Result` values (`{ok: true, value: ...}` or `{ok: false, error: ...}`) instead of hidden exceptions. That makes control flow honest and easy to read — until a parser, decoder, or tight math helper returns a `Result` ten million times per second. Previously, every single `Result.ok(x)` had to build a boxed shaped record in memory (even inside a region) just so the caller could immediately read `.ok` and `.value` and throw the wrapper away!

In **`v0.1.7`**, `stdlib/JytMirResultAbi.jyt` runs a **closed-MIR interprocedural analysis** across your program's internal call graph:
1. **Callee discovery:** It inspects every return site of an internal function over closed `JytIr` MIR opcodes. When every return path constructs a `Result` record (`ok`, `value`, `error`, `kind`, `code`) with a consistent ok-payload representation, the function qualifies for an **unboxed multi-return `__mret` sibling**.
2. **Predecessor-closure CFG dominance:** At every call site, `mret_compute_ok_guards` / `mret_propagate_guarded` computes predecessor-closure dominance across the caller's control-flow graph to prove that every `.value` read is strictly dominated by an `ok == true` branch and every `.error` read is strictly dominated by an `ok == false` branch (with zero escaping references to the wrapper object).
3. **ARM64 & x86_64 CPU-register multi-return:** `JytMirLlvm` emits an internal `__mret` sibling returning a first-class LLVM register aggregate — `{ i1, i64 }` (for `i64` / `bool`), `{ i1, double }` (for `f64`), `{ i1, ptr }` (for managed/boxed payloads), or `{ i1, [2 x i64] }` (for 16-byte German `JytStr`!). On both ARM64 (AAPCS64) and x86_64 (System V AMD64), those pairs travel straight back in CPU registers with **zero heap or region allocations** in hot loops — while the original boxed entrypoint stays available for dynamic or escaping callers!

### Tiny example & verified `v0.1.7` speedups

```jayotee
fn parse_port(n)
  if n < 1 or n > 65535
    return Result.error('port out of range')
  end
  return Result.ok(n)
end

# In a hot loop, calls parse_port__mret() -> returns { i1, i64 } straight in CPU registers!
let r = parse_port(8080)
if r.ok
  set total = total + r.value
end
```

```mermaid
flowchart LR
    CALL["Caller Hot Loop"] -->|"call parse_port__mret(8080)"| CALLEE["parse_port__mret"]
    CALLEE -->|"returns { i1 true, i64 8080 } in registers"| EXTRACT["Zero-alloc branch on ok (i1) + direct i64 value"]
    EXTRACT -->|"0 heap allocs!"| NEXT["Next Loop Iteration"]
```

**Measured `v0.1.7` wins:**
- **`i64` `Result` hot loop:** **31.2× faster**
- **`bool` `Result` hot loop:** **27.2× faster**
- **`f64` `Result` hot loop:** **6.5× faster**
- **3-deep `Result` propagation chain:** **4.8× faster**
- **Self-hosted compiler itself:** **348 internal `__mret` functions** automatically lowered, accelerating the JAyoTee compiler itself by **14%**!

### Where it lives in JAyoTee
- `stdlib/JytMirResultAbi.jyt` — closed-MIR interprocedural `Result` ABI analysis, return-site matching, predecessor-closure CFG dominance (`mret_propagate_guarded`), and call-site planning.
- `stdlib/JytMirLlvm.jyt` — emits `__mret` register-returning siblings (`{ i1, i64 }`, `{ i1, double }`, `{ i1, ptr }`, `{ i1, [2 x i64] }`) and rewrites dominated call sites.
- `test/regression_unboxed_result_multi_return.sh` — end-to-end regression suite verifying register multi-return lowering and parity.

### Go deeper
- [*LLVM Language Reference Manual — Aggregate Types & Multiple Return Values*](https://llvm.org/docs/LangRef.html#structure-type).
- ARM Limited, [*Procedure Call Standard for the Arm 64-bit Architecture (AAPCS64)*](https://github.com/ARM-software/abi-aa/blob/main/aapcs64/aapcs64.rst) & [*System V Application Binary Interface AMD64*](https://gitlab.com/x86-psABIs/x86-64-ABI) — why small `{ i1, T }` aggregates pass and return directly in registers.
- Swift Evolution / Compiler Docs, [*Error Handling Rationale & Calling Convention*](https://github.com/swiftlang/swift/blob/main/docs/ErrorHandlingRationale.rst) — register-carried error propagation in a value-oriented compiled language.

---

## 16. Flat Unboxed Record Arrays (`JYT_ARRAY_REPR_RECORD` AoS Value Types)

**Status:** **LIVE in `v0.1.7`!** *(Contiguous AoS value layout live today; optional SoA columnar specialization on deck for `v0.1.8+`)*

### Plain-English picture
Homogeneous arrays of numbers (`IntArray`, `FloatArray`, `BoolArray`) have long been stored as tight flat bytes in JAyoTee. But an array of a million records — like `[{id: 1, x: 1.5, y: 2.5}, ...]` — used to allocate a million separate shaped record objects scattered across memory and store an array of pointers to them. Every loop iteration chased a pointer to a cold cache line just to read one field!

In **`v0.1.7`**, JAyoTee introduces **`JYT_ARRAY_REPR_RECORD`** — a **contiguous Array-of-Structs (AoS)** backing buffer (`JytRecordArrayBuf`) inside `JytJsonArray`:
1. **Zero-intermediate `push` fusion:** When `JytMirLlvm` sees straight-line `push(arr, {a: ..., b: ...})` of a flat record literal, it fuses the literal straight into the next contiguous slot of `JytRecordArrayBuf` — never allocating a temporary `JytJsonObject` on the heap!
2. **Zero-boxing `arr[i].field` direct IC reads:** Scanning `arr[i].field` hits ThinLTO-inlined record-array inline caches (`jyt_llvm_array_borrow_record_field_ic_into`, `jyt_llvm_array_get_record_field_i64_ic`) that check the cached shape/slot and load directly from `buf + i * stride + field_offset` — **0 heap allocations during scans** and full hardware L1/L2 prefetching!
3. **100% transparent value semantics (COW, widening, region & shared-freeze safety):** If you share the array across bindings or actors (`refs > 1` or frozen-shared), updates trigger copy-on-write automatically; if you push a record with a different shape or a non-record element, the array transparently widens to boxed storage — and when an array lives inside a lexical memory region, materialized objects allocate cleanly inside the owning array's region via `owner_array` (`jyt_json_shaped_new_uninit_for_array` / `jyt_region_carve_aux_for`) so region lifetimes stay 100% sound!

### Layout comparison & verified `v0.1.7` speedups

```text
Pointer-chasing array of records (pre-v0.1.7):
  [ ptr0 | ptr1 | ptr2 ]  --->  scattered heap objects (pointer chases + headers!)

Flat unboxed AoS — JYT_ARRAY_REPR_RECORD (LIVE in v0.1.7):
  [ id0, x0, y0 | id1, x1, y1 | id2, x2, y2 ]  --> 1 contiguous block, 0 per-element headers!

Future optional SoA layout (on deck for v0.1.8+):
  ids: [ id0, id1, id2 ]
  xs:  [  x0,  x1,  x2 ]
  ys:  [  y0,  y1,  y2 ]                       --> pure SIMD column lanes!
```

**Measured `v0.1.7` wins (1,000,000-record push + field scan):**
- **7.5×–9× faster** end-to-end 1M-record push + scan
- **−56.2% peak RSS** (more than half the memory footprint eliminated!)
- **0 heap allocations** during `arr[i].field` scans

### Where it lives in JAyoTee
- `runtime/jyt_rt_internal.h` & `runtime/jyt_rt_containers.c` — `JYT_ARRAY_REPR_RECORD`, `JytRecordArrayBuf`, transparent COW/shared-freeze/widening, region-safe `owner_array` materialization (`jyt_json_shaped_new_uninit_for_array`), and zero-boxing field-scan ICs (`jyt_llvm_array_borrow_record_field_ic_into`, `jyt_llvm_array_get_record_field_i64_ic`).
- `stdlib/JytMirLlvm.jyt` — straight-line `push(arr, {flat...})` fusion and `arr[i].field` direct IC lowering.
- `test/regression_flat_record_arrays.sh` & `test/fixtures/native/flat_record_array_repr.c` — comprehensive COW, widening, region, and shared-freeze regression tests.

### Go deeper
- Mike Acton, [*Data-Oriented Design and C++*](https://www.youtube.com/watch?v=rX0ItVEVjHc) (CppCon 2014) — the famous talk on why memory layout dominates modern CPU performance.
- Richard Fabian, [*Data-Oriented Design*](https://www.dataorienteddesign.com/dodbook/) (2018).
- Ulrich Drepper, [*What Every Programmer Should Know About Memory*](https://people.freebsd.org/~lstewart/articles/cpumemory.pdf) (2007) — hardware prefetching and L1/L2 cache-line behavior.
- Zig Standard Library: [`MultiArrayList`](https://ziglang.org/documentation/master/std/#std.multi_array_list.MultiArrayList) (Struct-of-Arrays container design).

---

## 17. Runtime-Boundary Discipline (Invariant 18: Pure-JAyoTee Stdlib vs. Thin Hardware/Buffer PAL)

**Status:** **LIVE in `v0.1.7`!**

### Plain-English picture
When a standard library module feels slow, the tempting shortcut in any compiled language is: *"Just rewrite the whole JSON parser in C and call it from the runtime!"* That shortcut is a trap. Every parser or codec you drop into C becomes an opaque black box that LLVM can't specialize across callers, doubles the surface area for memory bugs, and steals motivation from making the compiler itself fast enough for *everyone's* JAyoTee code!

In **`v0.1.7`**, JAyoTee draws — and **mechanically enforces via Invariant 18** (`test/gate_zero_cruft_architecture.rb`) — a razor-sharp architectural boundary:
- **Codecs, formats, and high-level logic stay 100% pure JAyoTee** (`stdlib/`). Zero C JSON, YAML, Markdown, Base64, URL, or Hex parsers are permitted in `runtime/`, and the compiler is forbidden from secretly hijacking stdlib units into hidden C routines.
- **The C OS/Hardware PAL (`runtime/`) stays razor-thin** — strictly narrow hardware primitives, OS syscalls, raw dense buffer transfers, and exact IEEE-754 bit-level math that cannot be expressed directly in portable JAyoTee yet.

```mermaid
flowchart TD
    APP["Your App + Pure-JAyoTee stdlib/"] --> PURE["100% Pure JAyoTee (Compiled via MIR-SSA + LLVM -O3)"]
    PURE --> J["Json.decode (~118 MB/s, 16x faster in pure JAyoTee!)"]
    PURE --> TJ["Tensor.from_json / from_json_with"]
    PURE --> BH["Bytes.hash_slice (64-bit word mixing)"]
    PURE -->|"narrow ThinLTO boundary (Invariant 18 enforced)"| PAL["Thin Hardware / Buffer / OS PAL (runtime/)"]
    PAL --> TB["Tensor.from_bytes_with / to_bytes + lazy CPU GPU probe"]
    PAL --> BF["Bytes.find_byte (64-bit SWAR + SIMD memchr)"]
    PAL --> FP["jyt_float_parse_text (Clinger + Eisel-Lemire + strtod)"]
    PAL --> SF["Streams.fold_lines (per-handle lock-free shared_cross_thread)"]
```

Look how well that discipline pays off in **`v0.1.7`**:
- **Pure-JAyoTee `Json.decode`:** Rewriting the decoder cleanly in idiomatic pure JAyoTee (powered by unboxed `Result`, flat arrays, and `Bytes.find_byte` / `jyt_float_parse_text`) made `Json.decode` **16× faster — reaching ~118 MB/s in 100% pure JAyoTee** with zero C JSON parser!
- **Pure-JAyoTee `Tensor.from_json*` & `Bytes.hash_slice`:** All JSON tensor decoding and 64-bit byte-slice hashing live in readable, auditable `stdlib/Tensor.jyt` and `stdlib/Bytes.jyt`.
- **Thin PAL primitives that earn their keep in `runtime/`:**
  - **`Tensor.from_bytes_with` / `Tensor.to_bytes`** (`runtime/pal_tensor_api.inc`): direct bulk byte-buffer loads/dumps for dense `f64`/`f32`/`i64` tensors, paired with a **lazy CPU-only GPU probe** (`jyt_tensor_cpu_backends_ensure` in `runtime/pal_tensor.c`) so CPU workloads pay zero Metal/CUDA init cost.
  - **SWAR + SIMD `memchr` `Bytes.find_byte`** (`jyt_llvm_bytes_find_byte_i64` in `runtime/jyt_rt_bytes.c`): uses a 64-bit SWAR fast prefix for short spans (like newlines/delimiters) and falls straight into SIMD `memchr` for long spans.
  - **Clinger + Eisel-Lemire exact float parsing** (`jyt_float_parse_text` in `runtime/jyt_rt_bigint.c`): bit-exact IEEE-754 decimal-to-`double` conversion on the fast path with `strtod` fallback for extreme edge cases.
  - **Per-handle lock-free `Streams.fold_lines`** (`shared_cross_thread` atomic flag in `runtime/pal_fs_io.c`): unshared file handles stream line-by-line without touching a mutex, while any handle sent across an actor boundary atomically promotes to mutex-protected reads.

### Where it lives in JAyoTee
- `test/gate_zero_cruft_architecture.rb` — enforces **Invariant 18** (forbids C JSON/YAML/Markdown/Base64/URL/Hex files, symbols, and compiler stdlib hijacks).
- `docs/humans/runtime-boundary.md` — normative maintainer contract for what belongs in `stdlib/` vs. `runtime/`.
- `stdlib/Json.jyt`, `stdlib/Tensor.jyt`, `stdlib/Bytes.jyt` — pure-JAyoTee codecs and hashing.
- `runtime/pal_tensor_api.inc`, `runtime/pal_tensor.c`, `runtime/jyt_rt_bytes.c`, `runtime/jyt_rt_bigint.c`, `runtime/pal_fs_io.c` — narrow hardware/buffer/OS PAL helpers.

### Go deeper
- Daniel Lemire, [*Number Parsing at a Gigabyte per Second*](https://arxiv.org/abs/2101.11408) (Software: Practice and Experience, 2021) — the Eisel-Lemire exact float-parsing algorithm.
- William D. Clinger, [*How to Read Floating Point Numbers Accurately*](https://dl.acm.org/doi/10.1145/93542.93557) (PLDI 1990) — the Clinger exact fast path.
- IETF RFC 8259, [*The JavaScript Object Notation (JSON) Data Interchange Format*](https://datatracker.ietf.org/doc/html/rfc8259).

---

## 18. Direct LLVM Hardware Intrinsics (`Bits.*64` → Zero Lines of C)

**Status:** **LIVE in `v0.1.7`!**

### Plain-English picture
Every modern ARM64 and x86_64 processor ships dedicated 1-cycle silicon instructions for fundamental 64-bit bit twiddling: counting trailing zeros (`ctz`), counting leading zeros (`clz`), counting set bits (`popcount`), and flipping byte endianness (`bswap`).

Writing a C wrapper function for a single-cycle CPU instruction is the worst of both worlds: you pay C runtime maintenance overhead for something the CPU already knows how to do in one opcode! In **`v0.1.7`**, JAyoTee skips C entirely:
- `stdlib/Bits.jyt` declares four internal compiler-intrinsic externs (`jyt_intr_bits_ctz64`, `jyt_intr_bits_clz64`, `jyt_intr_bits_popcount64`, `jyt_intr_bits_bswap64`).
- `stdlib/JytMirLlvm.jyt` recognizes those four intrinsic names and emits LLVM's native hardware intrinsics directly into the IR stream — **`@llvm.cttz.i64`**, **`@llvm.ctlz.i64`**, **`@llvm.ctpop.i64`**, and **`@llvm.bswap.i64`** — with **0 lines of C**!
- LLVM lowers them straight to native machine instructions (`rbit`+`clz` / `clz` / `cnt` / `rev` on ARM64; `tzcnt` / `lzcnt` / `popcnt` / `bswap` on x86_64) right inside your caller's loop registers.

### Tiny example

```jayotee
import 'stdlib:Bits'

let mask = 0x0000_0000_0000_0100
let tz   = Bits.ctz64(mask)       # -> @llvm.cttz.i64(i64 %mask, i1 false)  => 8
let lz   = Bits.clz64(mask)       # -> @llvm.ctlz.i64(i64 %mask, i1 false)  => 55
let ones = Bits.popcount64(mask)  # -> @llvm.ctpop.i64(i64 %mask)           => 1
let rev  = Bits.bswap64(mask)     # -> @llvm.bswap.i64(i64 %mask)
```

### Where it lives in JAyoTee
- `stdlib/Bits.jyt` — public `Bits.ctz64`, `Bits.clz64`, `Bits.popcount64`, and `Bits.bswap64` APIs backed by `jyt_intr_bits_*` extern declarations.
- `stdlib/JytMirLlvm.jyt` — lowers `jyt_intr_bits_{ctz64,clz64,popcount64,bswap64}` directly to `@llvm.{cttz,ctlz,ctpop,bswap}.i64` (0 lines of C in `runtime/`).

### Go deeper
- [*LLVM Language Reference Manual — Bit Manipulation Intrinsics*](https://llvm.org/docs/LangRef.html#bit-manipulation-intrinsics) (`llvm.cttz`, `llvm.ctlz`, `llvm.ctpop`, `llvm.bswap`).
- Henry S. Warren Jr., *Hacker's Delight* (2nd ed., Chapters 5 & 7) — the classic reference for bit counting, SWAR word arithmetic, and byte reversal.

---

## Quick-Reference Index

| # | Concept | Status | Where It Lives | Try It Yourself |
|---|---|---|---|---|
| 1 | Lexing, Parsing & Core AST | Live `v0.1.7` | `stdlib/JytTokens.jyt`, `JytSyntaxTree.jyt`, `compiler/generated/` | `jayotee phase admit app.jyt -o out.json` |
| 2 | Resolution & Module Closure | Live `v0.1.7` | `stdlib/JytProgramResolution.jyt`, `JytNames.jyt`, `JytModuleCache.jyt` | `jayotee check app.jyt` |
| 3 | HIR & Koka-Style Desugaring | Live `v0.1.7` | `stdlib/JytHir*.jyt` | `jayotee phase hir out.json -o out.hir` |
| 4 | MIR-SSA, Facts, Liveness, Verify | Live `v0.1.7` | `stdlib/JytIr.jyt`, `JytMirSsa.jyt`, `Facts`, `Physical`, `Liveness`, `Verify` | `jayotee phase mir out.hir -o out.mir` |
| 5 | Perceus RC, Reuse, FBIP, COW, Scoped Undo | Live `v0.1.7` | `stdlib/JytMirOwnership.jyt`, `JytMirLlvm.jyt`, `runtime/jyt_rt_containers.c` | `jayotee explain --ownership app.jyt` |
| 6 | Memory Regions & Slabs | Live `v0.1.7` | `runtime/jyt_rt_alloc.c`, `stdlib/JytMirOwnership.jyt` | `jayotee explain --regions app.jyt` |
| 7 | German Strings (`JytStr` 16B) | Live `v0.1.7` | `runtime/jyt_str.h`, `runtime/jyt_str.c`, `runtime/jyt_rt_strings.c` | `jayotee explain --warn-boxed app.jyt` |
| 8 | Shaped Records & Inline Caches | Live `v0.1.7` | `runtime/jyt_rt_containers.c`, `stdlib/JytMirLlvm.jyt` | `jayotee build --release app.jyt` |
| 9 | LLVM IR, `-O3`, ThinLTO & Tier-0 | Live `v0.1.7` | `stdlib/JytMirLlvm.jyt`, `JytMirTier0.jyt`, `libjyt_rt_thinlto.a` | `jayotee phase llvm out.mir -o out.ll` |
| 10 | Cold Bootstrap & Stage-2 == Stage-3 | Live `v0.1.7` | `bootstrap.c`, `stdlib/JytMirC.jyt`, `seed/` | `make check-seed` / `./build/bootstrap fixpoint` |
| 11 | Actors, Mailboxes & `JytRailsWriter` | Core `v0.1.7` + `pkg:jyt_rails` | `runtime/jyt_rt_actors.c`, `stdlib/Actor.jyt`, `pkg:jyt_rails` | See [Actors and mailboxes](developers/12-actors-and-mailboxes.md) |
| 12 | `kqueue` / `epoll` / `io_uring` / `IOCP` & `AF_UNIX` | Live `v0.1.7` | `runtime/pal_web.c`, `jyt_runtime_web_*.inc`, `jyt_windows_iocp.c` | See [`stdlib:Web`](developers/stdlib/web.md) |
| 13 | AMX / Metal / CUDA & Mojo/MLIR | Live `v0.1.7` | `runtime/pal_tensor*.inc`, `stdlib/JytGpuCodegen.jyt`, `pal_gpu_kernel.c` | See [Machine learning](developers/stdlib/machine-learning.md) |
| 14 | AES-256-GCM, `Secret`, PQ (`ML-KEM`/`ML-DSA`) | AEAD+TLS `v0.1.7`; PQ APIs `v0.1.8+` | `stdlib/Crypto.jyt`, `stdlib/Secret.jyt`, `runtime/pal_crypto.c`, `pal_net_tls.c` | See [`stdlib:Crypto`](developers/stdlib/crypto.md) |
| 15 | Unboxed Multi-Return `Result` (`__mret`) | Live `v0.1.7` | `stdlib/JytMirResultAbi.jyt`, `stdlib/JytMirLlvm.jyt` | `jayotee phase llvm out.mir -o out.ll` |
| 16 | Flat Unboxed Record Arrays (AoS; SoA `v0.1.8+`) | Live `v0.1.7` | `runtime/jyt_rt_containers.c`, `stdlib/JytMirLlvm.jyt` | See `test/regression_flat_record_arrays.sh` |
| 17 | Runtime-Boundary Discipline (Invariant 18) | Live `v0.1.7` | `test/gate_zero_cruft_architecture.rb`, `stdlib/Json.jyt`, `runtime/pal_*.c` | See [Runtime boundary](humans/runtime-boundary.md) |
| 18 | Direct LLVM Hardware Intrinsics (`Bits.*64`) | Live `v0.1.7` | `stdlib/Bits.jyt`, `stdlib/JytMirLlvm.jyt` | `jayotee phase llvm out.mir -o out.ll` |

---

## Where to Go Next
- [Compiler pipeline (maintainer contract)](humans/compiler-pipeline.md) — exact stage invariants and forbidden duplication rules.
- [Compiler phases (CLI inspection guide)](developers/compiler-phases.md) — how to dump artifacts and profile phases.
- [Regions and Perceus reuse](developers/regions-and-reuse.md) — formal soundness proof of regions and reuse.
- [Idiomatic speed and `--warn-boxed`](developers/idiomatic-speed-and-warn-boxed.md) — how to write fast, allocation-free JAyoTee in practice.
