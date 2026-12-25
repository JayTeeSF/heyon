# Heyon REPL guide (`heyon` / `heyon -i`)

Interactive `heyon` (`tools/hey_repl.hey`) is Heyon's compiled interactive shell. There is no C syntax-tree interpreter: every accepted prompt entry compiles through the exact same eight-stage `HeySyntaxTree -> Core AST -> Tree HIR -> MIR-SSA -> HeyMirVerify -> HeyMirLlvm` pipeline as `heyon build`, loads as a session library via `Native.open`, and executes inside an isolated `Jobs` worker so runtime errors don't crash the prompt.

Start interactive Heyon with no arguments or with `-i` / `--interactive`:

```sh
./bin/heyon
./bin/heyon -i
./bin/heyon --interactive
```

Run a `.hey` file first and remain in an interactive session with all of its functions, modules, actors, workers, jobs, imports, and top-level `let` bindings available:

```sh
./bin/heyon -i example.hey
./bin/heyon --interactive example.hey arg1 arg2
```

(`heyon repl` exits with status `2` and reminds you to run `heyon` or `heyon -i`.)

## Persistent session generations

Each accepted prompt entry compiles a new session generation. Existing `let` bindings stay immutable; redefining a function or binding in a later prompt shadows the earlier generation cleanly and reports the updated signature.

Interactive `heyon` reads multi-line blocks until `end` and continues while `(`, `[`, or `{` remains open:

```heyon
fn greet(name)
  return 'Hello, ' + name
end

says greet('Ada')
```

```heyon
module Greetings
  fn greet(name)
    return 'Hello, ' + name
  end

  exposes greet forms: [:qualified, :unqualified]
end
```

## Imports

Imports follow the exact lexical module rules of `.hey` files. Public standard library namespaces such as `Text`, `Bytes`, `Collections`, and `Map` are in scope out of the box, and `exposing:` brings selected functions into bare or receiver scope:

```heyon
import 'stdlib:Text' exposing: [trim]
says trim('  Ada  ')
```

## Running inline code or files outside a session

When you don't need an interactive session, run inline expressions or source files through `heyon`:

```sh
./bin/heyon -e "says 40 + 2"
./bin/heyon path/to/program.hey arg1 arg2
```

For timing measurements, always use `heyon build` (or a warm `heyon FILE.hey` run) rather than timing prompt entries inside interactive `heyon`.

## History, reflection, and restricted evaluation

Interactive terminals persist history and support standard cursor movement plus Vim-style normal mode, while piped stdin transcripts run deterministically. Callables defined interactively retain normalized source and `<repl>` locations, and `stdlib:Eval` compiles restricted expressions inside an active session (`Eval.available?()` is `true` inside interactive `heyon` and `false` in standalone binaries).

## Verification

Persistent transcript specs live under `specs/repl/` and execute through the compiled REPL session host (`./libexec/test --repl`). See [Implementation status](implementation-status.md).
