# The Design of JAyoTee — A Course Reader

This folder is a self-contained reader on the design and implementation
of the **JAyoTee programming language**, written for an introductory
university course on programming-language design. No prior compiler
experience is assumed: every technical term is defined the first time
it appears, and each chapter builds only on the ones before it.

> **Scope note.** This reader describes JAyoTee in its finished
> architecture — the fully self-hosted toolchain. It does not describe
> historical or transitional forms of the compiler.

## How to read this book

Chapters 1–5 are about the *language*: what programs look like and what
they mean. Chapters 6–11 are about the *implementation*: the pipeline
that turns a JAyoTee program into a running executable, one stage per
chapter, ending with real file names and function signatures so you can
find your way around the source tree. Chapter 12 explains how a
compiler written in its own language can exist at all. The glossary
collects every defined term.

## Table of contents

| Chapter | Title | You will learn |
|---|---|---|
| [01](chapter-01.md) | What Is JAyoTee? | The language's goals, philosophy, and a first program |
| [02](chapter-02.md) | The Shape of the Compiler | The whole pipeline in one picture |
| [03](chapter-03.md) | A Tour of the Language | Variables, functions, control flow, strings |
| [04](chapter-04.md) | Values and Types | Scalars, boxed values, and type inference |
| [05](chapter-05.md) | The Concurrency Model | Actors, workers, jobs, and streams |
| [06](chapter-06.md) | The Front End: Parsing | From source text to a program graph |
| [07](chapter-07.md) | Semantic Analysis and HIR | Meaning, checking, and the first intermediate representation |
| [08](chapter-08.md) | MIR: The ABI Boundary | The typed, textual middle representation |
| [09](chapter-09.md) | The Back End: Emitting LLVM | From MIR to real machine-ready code |
| [10](chapter-10.md) | The Runtime and Linking | The small C library every program can lean on |
| [11](chapter-11.md) | Tooling: REPL, Specs, and Verification | How the language tests itself |
| [12](chapter-12.md) | Bootstrapping: A Compiler That Compiles Itself | Self-hosting and the fixed point |
| [G](glossary.md) | Glossary | Every term, alphabetized |

## A note for instructors

Each chapter ends with a few discussion questions. The diagrams are
[Mermaid](https://mermaid.js.org/) blocks, which render as images on
GitHub and most Markdown viewers. All file paths are relative to the
repository root, and all function signatures are quoted from the
sources, so the book doubles as an onboarding map for new contributors.
