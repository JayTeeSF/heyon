# REPL history, first-class functions, actors, and closures

## Persistent REPL history

The JAyoTee REPL stores commands across sessions. History selection follows this order:

1. `JYT_REPL_HISTORY`, when explicitly set;
2. `.ihyc` in the current directory, when present;
3. `$HOME/.ihyc`.

```sh
./bin/jayotee
```

Create project-local history with:

```sh
touch .ihyc
./bin/jayotee
```

The REPL removes inline `#` comments before evaluation and history persistence while preserving `#` inside quoted strings.

```text
jayotee> let answer = 42 # kept as code, comment omitted
jayotee> says answer
42
```

## Function values

Writing a function name without parentheses produces a callable value. Calling it directly still lets the compiler use the most efficient proven call path.

```jayotee
fn double(value)
  return value * 2
end

fn apply(value, callable)
  return callable(value)
end

program
  let operation = double
  says apply(21, operation)
end
```

Expected output:

```text
42
```

Imported module functions are also values:

```jayotee
import 'stdlib:Text'

program
  let formatter = Text.trim
  says formatter('  Ada  ')
end
```

Callables can be stored in arrays and objects:

```jayotee
let operations = [increment, double]
says operations[0](10)
says operations[1](10)

let pipeline = {normalize: Text.trim, transform: double}
says pipeline.normalize('  Ada  ')
says pipeline.transform(21)
```

## Callable transport

Callable identity is a real ref-counted runtime value. It is not converted to a function-name string when copied into an object, sent in an actor message, or carried in a Jobs payload.

```jayotee
actor worker
  receive message
  let callable = message.callable
  let result = callable(message.value)
  send message.reply_to, {result: result}
  exit
end
```

The callable's captured environment remains owned while the value is reachable.

## Actor definitions as values

Writing an actor definition name without `spawn` produces an actor-definition value:

```jayotee
actor printer
  receive message
  says message
  exit
end

program
  let definition = printer
  let process = spawn definition
  send process, 'Hello'
  join process
end
```

Dynamic actor spawning validates that the value is an actor definition and reports invalid values cleanly.

## Captured closures

JAyoTee's current explicit closure constructor is `bind`. Each call binds one leading argument and returns another callable with an owned environment:

```jayotee
fn multiply(factor, value)
  return factor * value
end

fn multiplier(factor)
  return bind(multiply, factor)
end

program
  let triple = multiplier(3)
  says triple(14)
end
```

Expected output:

```text
42
```

Anonymous nested `fn` syntax remains future ergonomic sugar. `bind` already provides the underlying callable identity, captured environment, lifetime, and dynamic-dispatch semantics without encoding identity as text.

## Compiler model

```text
source callable
      |
      v
semantic HIR Callable / ActorDefinition
      |
      v
ABI MIR callable / actor_definition
      |
      +---- direct known call ------> direct LLVM function call
      |
      +---- dynamic call -----------> generated program dispatcher
```

The dispatcher is generated from reachable JAyoTee functions and actors. Application functions are not embedded in the C runtime (`runtime/jyt_runtime_bundle.c`). Invalid arity and invalid callable operations produce bounded diagnostics.

The maintained product gate covers bare and module-qualified function values, callable parameters, arrays, objects, actor messages, Jobs payloads, actor-definition values, dynamic spawn, captured environments, and negative arity/binding cases through semantic HIR, ABI MIR, and direct LLVM.

See [functions in the language reference](../13-language-reference.md), [actors and mailboxes](../12-actors-and-mailboxes.md), and the current [functions and callable values guide](../functions-and-callables.md).
