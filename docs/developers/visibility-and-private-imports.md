# Module visibility and re-exports

Jayotee separates declaration visibility, module exposure, and importer selection.

## Private declarations

```jayotee
module Tokens
  fn tokenize(source)
    return scan(source)
  end

  private fn scan(source)
    # implementation helper
  end

  exposes tokenize forms: [:qualified, :unqualified]
end
```

`scan` is usable inside `Tokens` and unavailable outside it. Omitting a declaration from `exposes` also keeps it outside the public surface; `private` makes the intent explicit at the declaration.

## Imports are not re-exports

```jayotee
module Reports
  import './tokens.jyt'

  fn build(source)
    return Tokens.tokenize(source)
  end

  exposes build forms: [:qualified, :unqualified]
end
```

A caller importing `Reports` receives `Reports.build`, not `Tokens`. There is no implicit transitive export and therefore no special `private import` mechanism is needed to prevent one.

## Explicit facade re-export

```jayotee
module TextPrelude
  import 'stdlib:Text' exposing: [trim, split]
  import 'stdlib:Json' exposing: [parse, generate as stringify]

  exposes *
end
```

A facade's surface is still explicit and reflection-visible. Private helpers and unselected dependencies remain absent.

## Importer-side control

```jayotee
import './reports.jyt' exposing: [build]
import 'stdlib:Json' exposing: [generate as stringify]
import 'stdlib:BuiltIns' conceals: [format]
```

The importer may select, alias, narrow forms, or conceal bindings without changing the defining module.

## Reflection uses the same surface

`Reflection.module(...)` reports the authoritative exposure record: public names, original names, forms, operator symbols, and source locations. It does not guess from source declarations or expose private helpers.

## API design rule

Expose the smallest stable surface callers need. Keep parsing helpers, storage details, runtime handles, and compatibility adapters private. Every new exposure should have a source example and executable contract.
