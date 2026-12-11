# Jayotee reserved words and target-safe names

Jayotee reserves words that own source structure or expression meaning. Names used only by LLVM, C, a linker, or one operating system are not automatically reserved; generated symbols are private compiler details.

## Structural words

These words introduce declarations, control flow, concurrency, effects, imports, module surfaces, or executable specs:

```text
program  module  import  as  exposing  exposes  forms  conceals  private
fn  actor  worker  job  spec  end
let  set  state  if  elsif  else  case  when  while  until  for  in  return
spawn  supervise  send  receive  join  stop  sleep  await  exit
says  print  warn  write  log  fail
expect  stdout  stderr  error
```

Some words are meaningful only in a specific grammar position—for example `as` in an import selector or `forms:` on an exposure—but application bindings must not reuse them. `elsif`, `case` and `when` are recognized only at the start of a statement and followed by a space, so older code that names a variable `case` or `when` still works, but new code should not.

## Expression words

```text
true  false  nil  and  or  not
```

These have fixed expression meanings. `and` and `or` are the loosest boolean operators; `not` is the loose prefix negation. The symbolic forms `&&`, `||`, and `!` are separate operators with tighter precedence.

## Target/toolchain words remain legal Jayotee names

A target implementation may reserve words such as `double`, `switch`, or `static`. They remain legal Jayotee names:

```jayotee
fn combine(double, switch)
  let static = double + switch
  return static
end

program
  says combine(20, 22)
end
```

The compiler preserves the Jayotee-level names and privately canonicalizes generated symbols. Application code never refers to the generated spelling.

## Built-ins and imported names

Built-ins and module exports are lexical bindings, not another keyword list. A local declaration may shadow one under the ordinary warning rule, and an import may rename or conceal one. Prefer clear names even when shadowing is legal.

## Object keys

Object keys are data and may use syntax words, built-ins, or target-toolchain words. Prefer dot access for ordinary identifier-like fields and brackets for dynamic or colliding keys:

```jayotee
let response = {'display-name': 'Ada', length: 42, 'not': false}
says response['display-name']
says response['length']
says response['not']
```

See [Object field access](object-field-access.md) and [Operators and arithmetic](operators-and-arithmetic.md).
