# Reflection

Reflection reports compiler-owned callable and module metadata without changing lexical scope or exposing backend addresses.

```jayotee
import 'stdlib:Reflection'

fn greet(name)
  return "Hello, #{name}"
end

worker Doubler(message)
  return message * 2
end

program
  let info = Reflection.function(greet)
  says info.name
  says info.kind
  says info.arity
  says info.source
  says info.source_location.line
  says Reflection.function(Doubler).kind
end
```

This prints `greet`, `fn`, `1`, the three lines of `greet` from `fn greet(name)` to `end`, `3`, and `worker`.

The other callable calls read one field of the same record:

```jayotee
Reflection.arity(greet)
Reflection.source(greet)
Reflection.source_location(greet)
Reflection.function_name(greet)
```

## Callable metadata

`Reflection.function(callable)` returns one record:

```jayotee
{
  function: 'greet',
  name: 'greet',
  kind: 'fn',
  arity: 1,
  module: nil,
  source: "fn greet(name)\n  return \"Hello, #{name}\"\nend\n",
  source_location: {path: 'app.jyt', line: 3}
}
```

`function` is the canonical name, qualified by its module (`Shapes.area`) when the definition sits in one, and `name` is the name as written. `kind` is `fn`, `worker` or `actor`. `source` is the definition text with its parameters. A program run by the interpreter and the same program built natively give the same record, because both read the metadata generator. Without that metadata, a callable still reports its name, kind and arity.

Reflection is observational. It cannot mutate code, bypass module visibility, or change compilation.

## Module surfaces

The resolver and Reflection consume projections of the same module exposure facts. For each public binding, Reflection reports:

```jayotee
{
  name: 'map',
  public_name: 'map',
  symbol: 'List.map',
  kind: 'fn',
  arity: 2,
  forms: ['qualified', 'dotted'],
  source_location: {path: 'stdlib/List.jyt', line: 161}
}
```

`symbol` is the qualified name a caller writes. Private helpers are absent. Re-exported bindings retain their original identity and the facade exposure that made them public.

```jayotee
let list_info = Reflection.module('stdlib:List')
says list_info.exposures
```

`stdlib:BuiltIns` is the outer lexical module surface. Its bindings are concealable and participate in the same collision diagnostics as explicit imports.

## Source and distribution metadata

A built program embeds its reflection metadata; the interpreter generates the same metadata from the program source on the first Reflection call. REPL declarations retain `<repl>` locations; imported declarations retain their real source path. SDK and application builds preserve the same record shapes, so tooling does not depend on the caller's working directory.

Runtime `Module.load(...)` is separate. It returns a module value and does not create lexical names, receiver forms, or operator bindings.

The resolver and Reflection consume the same authoritative exposure records. See [Implementation status](implementation-status.md) for release availability; the Reflection shape above is the stable contract.
