# Jayotee REPL guide (`jayotee` / `jayotee -i`)

Interactive `jayotee` (`tools/jyt_repl.jyt`) is Jayotee's compiled interactive shell. There is no C syntax-tree interpreter: every accepted prompt entry compiles through the exact same eight-stage `HeySyntaxTree -> Core AST -> Tree HIR -> MIR-SSA -> HeyMirVerify -> HeyMirLlvm` pipeline as `jayotee build`, loads as a session library via `Native.open`, and executes inside an isolated `Jobs` worker so runtime errors don't crash the prompt.

Start interactive Jayotee with no arguments or with `-i` / `--interactive`:

```sh
./bin/jayotee
./bin/jayotee -i
./bin/jayotee --interactive
```

Run a `.jyt` file first and remain in an interactive session with all of its functions, modules, actors, workers, jobs, imports, and top-level `let` bindings available:

```sh
./bin/jayotee -i example.jyt
./bin/jayotee --interactive example.jyt arg1 arg2
```

(`jayotee repl` exits with status `2` and reminds you to run `jayotee` or `jayotee -i`.)

## Persistent session generations

Each accepted prompt entry compiles a new session generation. Existing `let` bindings stay immutable; redefining a function or binding in a later prompt shadows the earlier generation cleanly and reports the updated signature.

Interactive `jayotee` reads multi-line blocks until `end` and continues while `(`, `[`, or `{` remains open:

```jayotee
fn greet(name)
  return 'Hello, ' + name
end

says greet('Ada')
```

```jayotee
module Greetings
  fn greet(name)
    return 'Hello, ' + name
  end

  exposes greet forms: [:qualified, :unqualified]
end
```

## Imports

Imports follow the exact lexical module rules of `.jyt` files. Public standard library namespaces such as `Text`, `Bytes`, `Collections`, and `Map` are in scope out of the box, and `exposing:` brings selected functions into bare or receiver scope:

```jayotee
import 'stdlib:Text' exposing: [trim]
says trim('  Ada  ')
```

## Running inline code or files outside a session

When you don't need an interactive session, run inline expressions or source files through `jayotee`:

```sh
./bin/jayotee -e "says 40 + 2"
./bin/jayotee path/to/program.jyt arg1 arg2
```

For timing measurements, always use `jayotee build` (or a warm `jayotee FILE.jyt` run) rather than timing prompt entries inside interactive `jayotee`.

## History, reflection, and restricted evaluation

Interactive terminals persist history and support standard cursor movement plus Vim-style normal mode, while piped stdin transcripts run deterministically. Callables defined interactively retain normalized source and `<repl>` locations, and `stdlib:Eval` compiles restricted expressions inside an active session (`Eval.available?()` is `true` inside interactive `jayotee` and `false` in standalone binaries).

## Verification

Persistent transcript specs live under `specs/repl/` and execute through the compiled REPL session host (`./libexec/test --repl`). See [Implementation status](implementation-status.md).
