# Result values (`stdlib:Result`)

JAyoTee standard-library operations use one shared result shape instead of inventing a different success/error record in each module.

```jayotee
import 'stdlib:Result'
```

## Create and inspect a result

```jayotee
let ok = Result.ok({name: 'Ada'})
says Result.ok?(ok)
says Result.value(ok).name

let failed = Result.error_with('file_missing', 'file not found')
says Result.error?(failed)
says Result.code(failed)
says Result.message(failed)
```

Every result has the same core fields:

```text
kind   "result"
ok     boolean
value  success value or retained failure value
error  human-readable message
code   stable machine-readable code
```

## Preserve context instead of changing the shape

Use the helpers in `stdlib:Result` to add context or transform a result. Do not construct another `{kind: 'result', ...}` shape in an application module.

```jayotee
let contextual = Result.context(
  Result.error_with('network_timeout', 'request timed out'),
  'while fetching package metadata',
)

says Result.code(contextual)
says Result.message(contextual)
```

Modules may add fields such as source spans or validation details, but the core fields and meanings stay consistent.
