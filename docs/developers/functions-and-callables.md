# Functions and callable values

Functions are first-class immutable values. A declaration creates both a lexical binding and the callable invoked by call syntax.

## Declare and call

```jayotee
fn greet(name, punctuation = '!')
  return 'Hello, ' + name + punctuation
end

program
  says greet('Ada')
end
```

Defaults evaluate left to right. Required positional parameters precede optional parameters, rests, and named parameters.

## Pass without calling

```jayotee
fn double(value)
  return value * 2
end

fn apply(value, callable)
  return callable(value)
end

program
  says apply(21, double)
end
```

`double` is a callable value. `double(21)` invokes it.

## Store callables in ordinary values

```jayotee
let handlers = {
  save: save_document,
  quit: quit_application,
}

handlers.save(document)
```

Callable fields use their explicit arguments. Imported receiver forms are a separate statically resolved call shape; collisions produce a compile-time warning.

## Immutable callable pipelines

```jayotee
fn apply_pipeline(value, callables, index = 0)
  if index == callables.length
    return value
  end
  return apply_pipeline(callables[index](value), callables, index + 1)
end

program
  let pipeline = [double, increment]
  says apply_pipeline(21, pipeline)
end
```

No local rebinding is needed.

## Bound callables

`bind` captures leading arguments in an owned immutable environment:

```jayotee
fn add(left, right)
  return left + right
end

let add_ten = bind(add, 10)
says add_ten(32)
```

Bound and unbound callables may be stored in arrays/records and transported in actor or Job messages. JSON encoding rejects callables.

## Module functions

```jayotee
import 'stdlib:Text'

let formatter = Text.trim
says formatter('  Ada  ')
```

A module remains a namespace; an exposed function is an ordinary callable value.

## Actor definitions

Actor declarations are spawnable values:

```jayotee
actor Printer(prefix)
  receive value
    says prefix + value
  end
end

let actor_type = Printer
let printer = spawn actor_type('result: ')
```

Calling a non-callable, using the wrong arity, or spawning a non-actor definition produces a bounded language error.
