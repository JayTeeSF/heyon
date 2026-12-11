# Chapter 12 — Bootstrapping: A Compiler That Compiles Itself

Chapter 1 promised an answer to the riddle self-hosting creates: if
the Jayotee compiler is written in Jayotee, what compiled the compiler? This
chapter is the answer, and it introduces the last two ideas of the
course: **bootstrapping** and the **fixed point**.

## The riddle, and the historical answer

You cannot run Jayotee source without a Jayotee compiler, and the Jayotee compiler
*is* Jayotee source. Every self-hosted language (C, Rust, Go, and Jayotee
alike) breaks this circle the same way: at the beginning, someone
writes a first compiler in a language that already runs.

For Jayotee, that first compiler — call it the **seed** — was written in
C. The seed did not need to be beautiful, fast, or complete; it needed
only to compile the real compiler once. From there, development
proceeded in **stages**, and this staging vocabulary is standard
across the industry:

- **Stage 0** — the seed compiler (foreign-language implementation).
- **Stage 1** — the self-hosted compiler, as compiled *by Stage 0*.
- **Stage 2** — the self-hosted compiler, as compiled *by Stage 1*.

```mermaid
flowchart LR
    C0["Stage 0: seed compiler<br/>(written in C)"] -->|compiles| S1["Stage 1: Jayotee compiler<br/>(written in Jayotee,<br/>built by the seed)"]
    S1 -->|compiles the same source| S2["Stage 2: Jayotee compiler<br/>(built by itself)"]
    S2 -->|compiles the same source| S2b["Stage 2 again"]
    S2 === S2b
```

Once the language reached maturity, the seed retired from daily life.
Today no C code participates in compiling Jayotee: the toolchain you
studied in Chapters 6–10 is Stage 2 all the way down, and clean-slate
installs start from *published bootstrap artifacts* — pre-built,
checksummed compiler binaries for each platform, themselves products
of this process. The seed's role survives only as history and as a
documented recovery procedure of last resort.

## The fixed point: proving the circle closed

Staging raises a subtle question: how do you know Stage 1 and Stage 2
are *the same compiler*? They were built by different compilers (the
seed vs. itself), so bugs in either builder could make them differ.

The proof is the **fixed-point test**: use Stage 1 to compile the
compiler's source, producing Stage 2; then use Stage 2 to compile the
same source again. If the second output is **byte-identical** —
literally the same file, bit for bit — the compiler has stopped
changing under self-application. It is a *fixed point* of itself: any
influence of the seed has washed out, and compiler and language
definition agree perfectly.

Jayotee automates this check, and its release process re-proves the fixed
point rather than trusting it. Byte-identity may sound like an
extreme bar, but you saw in Chapter 11 that exact-output comparison is
Jayotee's house style: it is cheap to check, impossible to argue with, and
any drift — down to one byte — demands an explanation.

## Trust, all the way down

Bootstrapping is also a *security* story, first told in Ken
Thompson's famous lecture "Reflections on Trusting Trust": a malicious
compiler could recognize itself as input and propagate a back door
into every future generation, invisibly to source review. Defenses
map directly onto what you have learned:

- **Published, checksummed artifacts** pin exactly which binaries a
  build starts from.
- **The fixed-point test** ensures rebuilding from source converges to
  those same bytes.
- **Textual intermediate stages** (Chapter 8's MIR, Chapter 9's LLVM
  IR) mean every step of the translation is *inspectable* — a human
  can audit what went in and what came out at each boundary.

No single measure is a complete defense, but together they make the
toolchain's provenance a checkable claim instead of an act of faith.

## The end state

The finished architecture can now be stated in one paragraph, and you
know every term in it: Jayotee is a self-hosted language whose parser,
semantic analysis, HIR, MIR lowering, and LLVM emission are ordinary
Jayotee modules; whose only native components are a minimal runtime
library and a thin launcher/linker containing no language semantics;
whose every stage is pinned by exact-output specs behind gates; and
whose releases re-prove a byte-identical fixed point from published
bootstrap artifacts. Each promise in that sentence is one chapter of
this book.

## Discussion questions

1. Why is it acceptable — even wise — for a seed compiler to be slow
   and incomplete? What is the *minimum* a seed must do?
2. State precisely why byte-identity of Stage 2 with "Stage 2 rebuilt
   by itself" implies the seed's influence is gone. What does the
   argument assume?
3. Read about "Reflections on Trusting Trust." Which of Jayotee's three
   defenses would trouble Thompson's attacker most, and why?
