# Schema validation (`stdlib:Schema`)

`stdlib:Schema` validates ordinary immutable JAyoTee values with data-first
descriptors. Descriptors are JSON-shaped values, not callbacks or a second
language, so they can be stored, inspected, combined, and compiled through the
normal HIR/MIR/direct-LLVM pipeline.

```jayotee
import 'stdlib:Schema'
```

## Build a descriptor

```jayotee
let user_schema = Schema.object({
  name: Schema.string(),
  age: Schema.integer(),
  roles: Schema.array(Schema.string()),
  settings: Schema.map(Schema.string()),
  mode: Schema.enum(['safe', 'fast']),
  parent_id: Schema.one_of([Schema.integer(), Schema.nil_value()]),
}, ['name', 'age', 'roles', 'mode'], false)
```

Available constructors:

- `Schema.any()`
- `Schema.string()`
- `Schema.integer()`
- `Schema.number()`
- `Schema.boolean()`
- `Schema.nil_value()`
- `Schema.literal(value)`
- `Schema.enum(values)`
- `Schema.array(item_schema)`
- `Schema.array_between(item_schema, minimum, maximum)`
- `Schema.map(value_schema)`
- `Schema.object(properties, required, allow_extra)`
- `Schema.one_of(options)`

## Validate values

```jayotee
let result = Schema.validate({
  name: 'Ada',
  age: 37,
  roles: ['admin'],
  settings: {theme: 'dark'},
  mode: 'safe',
  parent_id: nil,
}, user_schema)

if result.ok
  says 'valid'
else
  for error in result.value
    says error.path + ': ' + error.code + ': ' + error.message
  end
end
```

`Schema.validate` returns a Result. Invalid values use code `schema_invalid` and
an array of errors. Each error includes:

```text
kind      schema_error
path      $.settings.theme
code      type
expected  string
actual    integer
message   expected string, got integer
```

Object paths use `$.field`; array paths use `$[index]`. Validation collects
multiple independent object/array/map errors instead of stopping at the first.

## Convenience helpers

```jayotee
Schema.valid?(value, descriptor)
Schema.errors(value, descriptor)
```

Use `valid?` for a boolean decision and `errors` when only the structured error
array is needed.

## Design boundary

Schema validation checks data shape and values. It does not download code,
execute callbacks, apply package publication policy, perform database queries,
or replace domain validation. Package registry/project manifests use this module
because their shapes are generic JSON contracts; application rules remain in the
owning application or package.
