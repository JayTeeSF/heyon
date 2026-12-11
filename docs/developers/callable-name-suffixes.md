# Callable name suffixes

Jayotee function and actor names may end in `?` or `!`:

```jayotee
fn ready?(value)
  return value == 'ready'
end

fn publish!(value)
  return value
end

actor writer!
  receive message
  says message
end
```

The suffix is part of the callable name. It does not add hidden runtime behavior:

- `?` conventionally marks a predicate that returns a boolean.
- `!` conventionally marks an operation whose mutation, I/O, failure, or other effect deserves attention.

Both suffixes work on top-level and module-qualified functions and actors, including
`Checks.ready?()`, `Store.publish!()`, and `spawn Workers.writer!`.

Only the final callable segment uses this convention. Locals, parameters, module
names, and object fields keep ordinary identifier or bracket-access rules.
