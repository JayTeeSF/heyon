# Quick start

You want to run your first Jayotee program and see native compilation in action right away. Within two minutes you'll build Jayotee, run a script, compile a standalone binary, and test an embedded spec.

## Build Jayotee

From a source checkout:

```sh
make -j8
```

Run a source file directly (Jayotee caches the compiled native binary so repeat runs take 2–3 ms):

```sh
./bin/jayotee hello.jyt
```

Build a standalone native executable — or add `--dev --tier0` during local iteration for fast dev builds:

```sh
./bin/jayotee build hello.jyt -o build/hello
./build/hello
```

## Your first program

Create `hello.jyt`:

```jayotee
program
  let user = {name: 'Ada', visits: 1}
  let next = {...user, visits: user.visits + 1}
  let {name, visits} = next
  says "#{name}: #{visits}"
end
```

What you'll see:

```text
Ada: 2
```

`user` never changes. `next` is a new immutable object, and `let {name, visits} = next` unpacks its fields cleanly in one line.

## Functions and receiver calls

```jayotee
fn greet(user, punctuation = '!')
  return 'Hello, ' + user.name + punctuation
end

program
  let user = {name: 'Ada'}
  says greet(user)
end
```

A function exposed for dotted use can also be written with receiver syntax:

```jayotee
user.greet('!')
```

The resolver turns that into `greet(user, '!')` at compile time. There's no runtime method lookup.

## Modules and standard library calls

Every module declares its public surface explicitly:

```jayotee
module Greetings
  fn greet(user)
    return 'Hello, ' + user.name
  end

  private fn normalize_name(name)
    return name
  end

  exposes greet forms: [:qualified, :unqualified, :dotted]
end
```

A bare import adds the qualified module name only — standard library modules follow the same rule (for example, `import 'stdlib:Time'` then `Time.now_ns()`):

```jayotee
import './greetings.jyt'

program
  says Greetings.greet({name: 'Ada'})
end
```

To adopt selected names into your file, list them with `exposing:`:

```jayotee
import './greetings.jyt' exposing: [greet]

program
  says greet({name: 'Ada'})
end
```

See [Modules and imports](modules-and-packages.md) for the complete contract.

## Arrays, objects, and destructuring

```jayotee
program
  let names = ['Ada', 'Grace']
  let expanded = [...names, 'Katherine']
  let [first, second, third] = expanded
  let indexed = {Ada: 1, Grace: 2}

  says third
  says indexed.Grace
end
```

Use dot access for a known field and brackets for a dynamic key:

```jayotee
let field = 'Grace'
says indexed[field]
```

Watch out: out-of-bounds indexing fails fast at run time instead of quietly returning `nil`.

## Operators

```jayotee
program
  says 2 + 3 * 4
  says 1 << 4
  says 0b1100 & 0b1010
  says true && false || true
  says 1 ..< 4
  says 1 .. 4
end
```

Operator shape is fixed by the language registry. Imports can supply or override an operator's meaning for one file, but can't change its precedence or associativity. See [Operators and arithmetic](operators-and-arithmetic.md).

## Embedded specs and everyday tools

Every Jayotee file can carry its own executable specs right next to the code:

```jayotee
spec 'answer'
  expect stdout "42\n"
end

program
  says 40 + 2
end
```

Run the spec, auto-fix warnings, or inspect how Jayotee compiled your hot loops:

```sh
./bin/jayotee test answer.jyt
./bin/jayotee fix --check answer.jyt
./bin/jayotee explain --ownership --regions answer.jyt
```

For editor hover, completions, and live diagnostics, point your editor at `./bin/jayotee lsp`.

## Next

- [Language guide](01-language-guide.md)
- [Language reference](13-language-reference.md)
- [Functions and callables](functions-and-callables.md)
- [Actors and mailboxes](12-actors-and-mailboxes.md)
- [Command line](command-line.md)
