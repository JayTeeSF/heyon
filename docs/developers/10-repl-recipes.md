# REPL Recipes

All examples in this file can be pasted into `./bin/jayotee` (or `./bin/jayotee -i`).

In an interactive terminal, use Up arrow to repeat earlier top-level commands
and Down arrow to move forward through history. The prompt starts in insert
mode; press Esc for Vim normal mode (`h`/`l`, `0`, `^`, `$`, `w`, `b`, `x`, `D`,
`d$`, `C`, `r<char>`) and use `i`, `a`, `I`, or `A` to resume insertion.

## Hello

```jayotee
says 'Hello from the REPL'
quit
```

## Values and comparisons

```jayotee
let name = 'JAyoTee person'
let answer = 40 + 2
says 'Hello, ' + name
says 'Count: ' + answer
says answer == 42
says answer > 10
quit
```


## JSON/hash object

```jayotee
let doc = {'name':'JAyoTee','visits':2,'ok':true}
doc.name
doc = {...doc, visits: doc.visits + 1}
doc.to_json
quit
```


## JSON arrays

```jayotee
let xs = [1, 2]
xs = [...xs, {name:'JAyoTee'}]
xs[2]
xs.to_json
quit
```

## Modules around JSON values

```jayotee
module Users
  fn name(user)
    return user.name
  end

  fn bump_seen(user)
    return {...user, seen: user.seen + 1}
  end
end

let user = {name:'Ada', seen:1}
Users.name(user)
user = Users.bump_seen(user)
user.seen
quit
```

## Control flow

```jayotee
let count = 5
if count > 3
  says 'big'
else
  says 'small'
end
quit
```

## Echo actor

```jayotee
actor echo
  receive msg
  says msg
end

let p = spawn echo
send p, 'ping'
stop p
quit
```

## Counter actor with state

```jayotee
actor counter(label)
  state count = 0
  receive msg

  if msg == 'inc'
    set count = count + 1
    says label + ': ' + count
  else
    if msg == 'stop'
      exit
    end
  end
end

let visits = spawn counter('visits')
send visits, 'inc'
send visits, 'inc'
send visits, 'stop'
join visits
quit
```

## Paste a whole file

```jayotee
spec 'actor echo'
  expect stdout "ping\n"
end

actor echo
  receive msg
  says msg
end

program
  let p = spawn echo
  send p, 'ping'
  stop p
end

quit
```

## Message chain

```jayotee
actor sink
  receive msg
  says msg
end

actor relay(next)
  receive msg
  send next, msg
end

let sink_actor = spawn sink
let third = spawn relay(sink_actor)
let second = spawn relay(third)
let first = spawn relay(second)

send first, 'around the chain'

stop first
stop second
stop third
stop sink_actor
quit
```

## Real JAyoTee process ring

```jayotee
actor ring_node(id)
  state next = nil
  receive msg

  if next == nil
    set next = msg
  else
    if msg == -1
      send next, -1
      exit
    else
      if msg > 0
        says 'node ' + id + ' hop ' + msg
        send next, msg - 1
      else
        says 'node ' + id + ' done'
        send next, -1
        exit
      end
    end
  end
end

let n1 = spawn ring_node(1)
let n2 = spawn ring_node(2)
let n3 = spawn ring_node(3)

send n1, n2
send n2, n3
send n3, n1

send n1, 5

join n1
join n2
join n3
quit
```

## C runtime process ring demo

This still exists as a quick runtime stress smoke:

```jayotee
ring 5 12
quit
```

## Runtime error example

```jayotee
says 'oops' - 1
fail 'boom'
quit
```


## Functions

```jayotee
fn greet(name)
  return 'Hello, ' + name
end

fn add(a, b)
  a + b
end

says greet('JAyoTee person')
says add(40, 2)
functions
quit
```
