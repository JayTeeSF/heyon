# Fields, callable fields, and receiver calls

Jayotee uses dot syntax for fixed fields and for statically resolved receiver calls. The parser records the shape; the resolver selects the binding.

## Fixed fields

```jayotee
let user = {
  name: 'Ada',
  profile: {city: 'San Francisco'},
  friends: [{name: 'Grace'}],
}

says user.name
says user.profile.city
says user.friends[0].name
```

For an identifier-like key, `value.name` reads that fixed field. Brackets are the general form for a computed or punctuated key:

```jayotee
let field = 'name'
says user[field]

let response = {'content-type': 'text/plain'}
says response['content-type']
```

Array indexes remain bracketed.

On a JSON object, bare-dot access reads a present field before a same-named
native receiver accessor. For example, if a record has a `keys` field,
`record.keys` reads that field; when the field is absent, the receiver's `keys`
accessor applies. Use `record['keys']` when you want the exact field regardless
of accessor fallback. Explicit calls such as `len(record)` continue to request
the named function directly.

## Immutable updates

Field access does not make records mutable:

```jayotee
let user = {name: 'Ada', visits: 2}
let next = {...user, visits: user.visits + 1}
```

Assignments such as `user.visits = 3` and `user['visits'] = 3` are not mutation syntax.

## Callable fields

A field may contain a callable:

```jayotee
let action = {run: process}
action.run(payload)
```

That invokes the callable stored in `run` with the explicit arguments shown. It does not insert `action` as an argument.

## Imported receiver forms

A function exposed for dotted use inserts the receiver as argument one:

```jayotee
import './accounts.jyt' exposing: [deposit] forms: [:dotted]

let updated = account.deposit(25)
# deposit(account, 25)
```

Every segment in a chain resolves independently.

## Collision rule

When `value.name(...)` could mean either a callable field or an imported receiver form, lexical nearest/latest selection chooses the meaning and the compiler warns with both source locations.

Make the intent explicit by using one of these forms:

```jayotee
value['name'](argument)       # callable field
Module.name(value, argument)  # qualified module function
renamed(value, argument)      # aliased unqualified import
```

There is no prototype search, class dispatch, mutable `this`, or global search for a function whose spelling happens to match the field.

## Compiler contract

```text
postfix syntax shape -> resolver candidate set -> selected binding/call shape -> HIR
```

Lower stages consume that decision. They do not reinterpret dotted source text.
