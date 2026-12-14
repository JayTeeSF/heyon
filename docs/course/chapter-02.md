# Chapter 2 — The Shape of the Compiler

A **compiler** is a program that translates source code into a form a
machine can execute. JAyoTee's compiler does this in *stages*, where each
stage consumes the previous stage's output and produces something a
little closer to machine code. This chapter is the map; Chapters 6–10
walk each stage in detail.

## The pipeline in one picture

```mermaid
flowchart LR
    SRC["JAyoTee source<br/>(.jyt files)"] --> P["Parser<br/><i>JytSyntaxTree</i>"]
    P --> SEM["Semantic analysis<br/><i>JytProgramResolution + JytHir</i>"]
    SEM --> HIR["HIR<br/>(typed program IR)"]
    HIR --> LOW["Lowering<br/><i>JytMir</i>"]
    LOW --> MIR["MIR<br/>(SSA ABI IR)"]
    MIR --> EMIT["LLVM emission<br/><i>JytMirLlvm</i>"]
    EMIT --> LL[".ll file<br/>(LLVM IR text)"]
    LL --> LINK["Object + link<br/>(thin native step)"]
    LINK --> EXE["Executable"]
    RT["Runtime PAL<br/>(jyt_runtime_bundle.c)"] -.->|linked in when needed| LINK
```

Modules written in *italics* above are ordinary JAyoTee source files in
`stdlib/`. Only the last step (turning LLVM IR into an executable) and
the runtime library are native code — and neither one understands the
JAyoTee language.

## What each stage is, in plain words

**Parsing** (Chapter 6). The **parser** reads your source text and
checks that it is grammatically well-formed — that `fn`, `end`, quotes
and brackets all line up — and builds a structured, machine-friendly
description of the program. Along the way it resolves **imports**:
statements like `import 'stdlib:Text'` that pull other modules into
your program. JAyoTee resolves the entire import graph up front, so later
stages see one self-contained program. (Many compilers split this
stage into a *tokenizer* that groups characters into words and a
parser that groups words into structure; Chapter 6 shows how JAyoTee
organizes that work.)

**Semantic analysis** (Chapter 7). Grammar is not meaning. *Semantic*
checks answer questions grammar cannot: Does this function exist? Is
it called with the right number of arguments? What is the type of this
variable? The result of this stage is JAyoTee's first **intermediate
representation** — an **IR** is simply a data format a compiler uses
internally between source and machine code. JAyoTee's first IR is called
**HIR** ("high-level IR"): the program with its structure resolved and
every expression annotated with a type.

**Lowering to MIR** (Chapter 8). **Lowering** means translating a
representation into a less abstract one — closer to what the machine
does, with the conveniences compiled away. JAyoTee lowers HIR into **MIR**
("mid-level IR"), and here JAyoTee makes an unusual, load-bearing choice:
MIR is *plain text* with a stable, documented format. You can print
it, read it, diff it, and write tests against it. MIR is JAyoTee's **ABI
boundary** — an **ABI** (application binary interface) is a contract
about representation that both sides of a boundary agree never to
break casually. Everything above MIR is free to evolve; everything
below it can trust the format.

**LLVM emission** (Chapter 9). **LLVM** is a widely used, open-source
compiler infrastructure; its own textual IR (a `.ll` file) can be
turned into fast machine code for essentially every mainstream
processor. JAyoTee's back end, the `JytMirLlvm` module, translates MIR
into LLVM IR text. By targeting LLVM, JAyoTee gets decades of optimization
and portability work for free — while keeping every *decision* about
what code to generate in JAyoTee source.

**Linking** (Chapter 10). The final native step assembles the LLVM IR
into an object file and **links** it — combines it with the runtime
library and the operating system's startup code — producing the
executable you run.

## Why stages at all?

Three reasons, and they recur throughout this book:

1. **Each stage is testable alone.** JAyoTee's test suite contains
   thousands of *specs* (executable expectations, Chapter 11), many of
   which pin the exact output of a single stage — "this source must
   produce exactly this MIR."
2. **Stages localize change.** A new syntax feature touches the
   parser and HIR; a new optimization touches emission. The MIR
   contract in the middle keeps the halves honest.
3. **Stages make self-hosting tractable.** Chapter 12 shows that a
   compiler that can print its own intermediate output at every stage
   is a compiler you can *prove* rebuilt itself correctly.

## Where things are (orientation)

| Stage | Lives in | Language |
|---|---|---|
| Parser | `stdlib/JytTokens.jyt`, `stdlib/JytSyntaxTree.jyt` | JAyoTee |
| Semantics + HIR | `stdlib/JytProgramResolution.jyt`, `stdlib/JytHir.jyt` | JAyoTee |
| MIR lowering | `stdlib/JytMir.jyt` | JAyoTee |
| LLVM emission | `stdlib/JytMirLlvm.jyt` | JAyoTee |
| Pipeline driver | `tools/jyt_selfc_pipeline.jyt` | JAyoTee |
| Runtime PAL | `runtime/jyt_runtime_bundle.c` (`runtime/jyt_rt_*.c`, `runtime/pal_*.c`) | C |
| Launcher + linker step | thin native `jayotee` driver (`runtime/jyt_cli_driver.c`) | C |

Chapters 6–10 give per-file function signatures for each of these.

## Discussion questions

1. MIR being *text* costs some compile-time performance (printing and
   re-parsing between stages). List two engineering benefits that JAyoTee
   buys with that cost, and name a compiler you know that made the
   opposite choice.
2. Why is it valuable that the native launcher and runtime contain no
   language semantics? What could go wrong in a project where "just a
   little" parsing lived in C?
3. Sketch the pipeline for a language you use. Which of JAyoTee's stages
   does it merge or skip?
