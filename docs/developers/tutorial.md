# Build an application with Jayotee

This task-oriented tutorial grows a small application from values and functions into isolated state, bounded background work, and a web endpoint. For a concept-by-concept introduction whose programs can all be executed directly, begin with the [Tour of Jayotee](02-tour-of-jayotee.md).

Jayotee is an alpha compiled language for small, readable programs that still want native builds, actor-style concurrency, immutable data, built-in specs, and a path toward self-hosted tooling.

Jayotee's quickest story is web-shaped: describe a route, handle a request with normal functions, return immutable response values, and move expensive work to Jobs when needed. The official web path is [`stdlib:Web`](stdlib/web.md).

This tutorial teaches the application-facing surface. Lower-level runtime, backend, and release-tracking details belong in the human maintainer records.

For deeper application work, continue with [stateful files and mappings](tutorials/stateful-io-handles.md), [processes and networking](tutorials/processes-pipes-and-networking.md), and [functions and callable values](functions-and-callables.md).

## How to read examples

Each larger example starts with a small contract block before the code:

- **What it does** explains the user-facing behavior.
- **Important calls** lists the main stdlib calls and what shape they return.
- **Expected output** shows what you should see.

Inspect signatures for cataloged symbols from the terminal with `./bin/jayotee doc SYMBOL`.

Before choosing names, read [Jayotee reserved words and backend-safe names](reserved-words.md). Jayotee syntax words and backend-only C11 keywords are deliberately different categories.

## Hello

**What it does:** prints one line and also acts as its own test.

Create `hello.jyt`:

```jayotee
spec 'hello'
  expect stdout "Hello, Jayotee!\n"
end

program
  says 'Hello, Jayotee!'
end
```

Run it:

```sh
./bin/jayotee hello.jyt
./bin/jayotee test hello.jyt
```

Expected output:

```text
Hello, Jayotee!
```

`program` is the entry point. `spec` is an executable contract for the file.

## A tiny web app over a real socket

Create `hello_web.jyt`:

```jayotee
import 'stdlib:Web'

module GreetingController
  fn show(request)
    return Web.json({message: 'Hello from Jayotee!', path: request.path})
  end
end

program
  let routes = Web.routes([
    Web.get('/', GreetingController.show)
  ])

  Web.serve(routes, {
    host: '127.0.0.1',
    port: 3072,
    workers: 0
  })
end
```

Start it in one terminal:

```sh
./bin/jayotee hello_web.jyt
```

Call the live TCP server from another terminal:

```sh
curl http://127.0.0.1:3072/
```

Expected response:

```json
{"message":"Hello from Jayotee!","path":"/"}
```

The `Web.serve(...)` call spans several lines because a statement continues while a `(`, `[`, or `{` opened in it is still unclosed. No continuation characters are needed; forgetting the closer is a precise error such as `unterminated '(' opened on line N`.

`workers: 0` asks the runtime to use its online-CPU default. Keep socket workers focused on request parsing and responses; enqueue slow or retryable work through Jobs. `Web.service(routes, options)` returns a composable service descriptor. Pure `Web.dispatch(...)` remains useful for fast controller specs, but both are test/composition boundaries—not substitutes for the live `Web.serve(...)` server demonstrated above.

See the [web stdlib guide](stdlib/web.md) for the maintained foundation. Higher-level server/client packages document their own APIs and compatibility outside the Jayotee repository.

## Strings

Use single quotes for ordinary strings. Use double quotes when you need interpolation or escape sequences.

```jayotee
program
  let name = 'Ada'
  says 'plain text'
  says "hello #{name}"
end
```

Expected output:

```text
plain text
hello Ada
```

## Converting between numbers and text

**What it does:** converts text to an integer and an integer to text with the Ruby-style conversions `to_i` and `to_s`.

**Important calls:**

| Form | Meaning |
|---|---|
| `value.to_i` (or `to_i(value)`) | converts to an integer |
| `value.to_s` (or `to_s(value)`) | converts to a string |
| `string * count` | repeats a string: `'ab' * 3` is `'ababab'` |

```jayotee
program
  let port = '8080'.to_i
  says port + 1
  says 42.to_s + '!'
  says 'ab' * 3
end
```

Expected output:

```text
8081
42!
ababab
```

Conversions are how Jayotee code controls a value's type: there are no type annotations in user code. When a value could be either text or a number and the difference matters, write `value.to_i` or `value.to_s` at the point of use.

## Values, bindings, and interpolation

**Important calls and operators:**

| Form | Meaning |
|---|---|
| `let name = value` | creates a binding in the current scope |
| `set name = value` | rebinds an existing local name |
| `#{expr}` | interpolates an expression into a double-quoted string |
| `nil` | empty/no-value sentinel |
| `==` | equality comparison |

```jayotee
program
  let name = 'Ada'
  let answer = 40 + 2

  says "Hello, #{name}!"
  says "answer: #{answer}"
  says answer == 42
  says nil
end
```

Expected output:

```text
Hello, Ada!
answer: 42
true
nil
```

Jayotee source currently avoids visible type ceremony. The compiler and runtime still collect type and shape facts for optimization and backend lowering.

There is no dedicated `const` form yet. Treat `let` bindings as normal scoped bindings today; any future `const` syntax must include parser, REPL, HIR/MIR/LLVM, and diagnostic contracts.

## Immutable arrays, maps, and collection helpers

For the complete lookup and collision rules, see [Object field access](object-field-access.md).

Jayotee arrays and maps are immutable values. Updating a collection returns a new value.

**Important calls and operators:**

| Form | Meaning |
|---|---|
| `[...xs, value]` | returns a new array with `value` appended |
| `{...obj, key: value}` | returns a new map with updated fields |
| `xs[index]` | reads an array item |
| `obj.field` | reads a field from a map |
| `value.to_json` | renders a Jayotee value as JSON text |

```jayotee
program
  let names = ['Ada', 'Grace']
  let more = [...names, 'Katherine']
  says more.to_json
  says more[1]

  let user = {name: 'Ada', visits: 1}
  let next = {...user, visits: user.visits + 1, city: 'SF'}
  says next.to_json

  # Original values are unchanged.
  says names.to_json
  says user.to_json
end
```

Expected output:

```text
["Ada","Grace","Katherine"]
Grace
{"name":"Ada","visits":2,"city":"SF"}
["Ada","Grace"]
{"name":"Ada","visits":1}
```

For higher-level collection algorithms, import `stdlib:Collections`. Receiver-oriented functions then read naturally as `names.uniq`, `names.includes?('Ada')`, `items.chunk(20)`, or `records.group_by_key('team')`. Constructors without a receiver, such as `Collections.range(2, 5)`, remain module calls. See [Collection method syntax](collection-method-sugar.md). Chains may begin from any expression, so boundary code can read `Jsonl.decode(source).sort(compare).take(20).to_json` without temporary variables or embedded algorithms.

## JSON is a boundary

Jayotee object and array literals are core values. JSON is a codec over those values.

**Important calls:**

| Call | Arguments | Returns |
|---|---|---|
| `Json.decode(text)` | JSON text | Jayotee object/array/string/number/bool/nil value |
| `Json.encode(value)` | Jayotee value | JSON text |
| `keys(map)` | map | array of string keys |

```jayotee
import 'stdlib:Json'

program
  let user = Json.decode("{\"name\":\"Ada\",\"visits\":1}")
  let next = {...user, visits: user.visits + 1}

  says Json.encode(next)
  says next.keys.to_json
end
```

Expected output:

```text
{"name":"Ada","visits":2}
["name","visits"]
```

This keeps the language data model independent from any one wire format while preserving convenient JSON-shaped literals.

## Functions

Function names may end in `?` for predicates or `!` for operations whose effects
deserve attention. These are naming conventions, not hidden behavior; see
[Callable name suffixes](callable-name-suffixes.md).

**Important forms:**

| Form | Meaning |
|---|---|
| `fn name(args...) ... end` | defines a function |
| `return value` | returns immediately |
| final expression | can be the function result in the supported subset |

```jayotee
fn greet(name)
  return "Hello, #{name}!"
end

fn badge(name, visits)
  "#{name}: #{visits}"
end

program
  says greet('Ada')
  says badge('Grace', 2)
end
```

Expected output:

```text
Hello, Ada!
Grace: 2
```

A bare `return` exits the current function/program with no explicit value, which behaves as `nil` in value contexts.

Functions and actor definitions are first-class values. They can be stored in arrays and objects, sent through actor messages and Jobs payloads, invoked or spawned dynamically, and partially applied with `bind`. See [Functions and callable values](functions-and-callables.md). Do not use function-name strings as a substitute for callable values.

## Scope, modules, and imports

Modules group related functions and actors. Imports link definitions from another source file into the entry program.

Current scope rules are intentionally conservative:

- `let` bindings created inside `program`, `fn`, `actor`, loops, or branches are local to that block/function-style scope.
- Module members live in their module namespace and should be called with the module prefix, such as `Greeter.hello(user)`.
- Imports make another file's definitions available, but imported module members are still module-qualified.
- There is no user-facing global variable scope today. Top-level source should contain imports, modules, actors, functions, specs, and one `program` entry point, not mutable global state.
- There is no implicit main/root namespace automatically injected into every module. Shared state should be passed as values or returned from functions.

`lib/greeter.jyt`:

```jayotee
module Greeter
  fn hello(user)
    return 'Hello, ' + user.name
  end
end
```

`main.jyt`:

```jayotee
import 'lib/greeter.jyt'

program
  let user = {name: 'Ada'}
  says Greeter.hello(user)
end
```

Expected output:

```text
Hello, Ada
```

Modules plus immutable maps are the current organization path. Jayotee does not need classes to start building useful programs.

Application and package namespaces should normally use `UpperCamelCase`, while ordinary values remain lowercase. This is a readability convention; lexical values still win semantically. For example, a parameter named `result` makes `Result.ok` a field access even when `stdlib:Result` is imported elsewhere in the file.

Python-like import conveniences such as `from Greeter import hello`, import aliases, or explicit re-export lists are useful future ergonomics, but they should be added deliberately with collision diagnostics and canonical-symbol support. Until that slice lands, examples should prefer explicit module prefixes because they make scope and ownership obvious.

## Control flow and loops

Use `let` for a new binding and `set` to rebind a local name. `if`/`else`, `while`, `until`, and `for ... in` are the everyday control-flow forms.

**Important forms:**

| Form | Meaning |
|---|---|
| `if expr ... else ... end` | branch on truthiness |
| `while expr ... end` | repeat while a condition remains true |
| `until expr ... end` | repeat until a condition becomes true |
| `for name in collection ... end` | iterate over an array-like value |
| `fail message` | stop with a runtime error |
| `return value` | exit the current function/program |

```jayotee
program
  let total = 0

  while total < 2
    set total = total + 1
  end

  until total == 3
    set total = total + 1
  end

  for name in ['Ada', 'Grace']
    says 'hi ' + name
  end

  if total == 3
    says 'done'
  else
    fail 'unexpected total'
  end
end
```

Expected output:

```text
hi Ada
hi Grace
done
```

For hot loops, keep counters and strings in simple locals. That gives HIR/MIR analysis and LLVM code generation the best chance to keep values in efficient local representations instead of using the generic value path.

## I/O

The complete guides cover [the common I/O model](io.md), [stateful files and mappings](tutorials/stateful-io-handles.md), and [processes, pipes, TCP, UDP, readiness, and cancellation](tutorials/processes-pipes-and-networking.md).


Jayotee has small public I/O statements today.

**Important calls/statements:**

| Form | Meaning |
|---|---|
| `says value` | stdout plus newline |
| `print value` | stdout without newline |
| `warn value` | stderr plus newline |
| `write value` | stdout without newline |
| `write path, text, mode` | writes text to a file |
| `log path, text` | appends text to a log file |
| `read(path)` | reads a file as text |

```jayotee
program
  says 'line'
  print 'partial'
  write ' value'
  says ''
  warn 'careful'

  write 'build/tutorial.txt', "first\n", 'w'
  log 'build/tutorial.log', 'started'

  let text = read('build/tutorial.txt')
  says text
end
```

The architecture goal is target-oriented I/O: files, sockets, buffers, and event loops plug into stable plumbing while higher-level convenience belongs in libraries.

## Actors

Start with the progressive [concurrency and Jobs guide](concurrency-and-jobs.md).

Actor names may also end in `?` or `!`, including module-qualified forms such as
`spawn Workers.writer!`.

Actors own state and communicate with messages.

**Important forms:**

| Form | Meaning |
|---|---|
| `actor name(args...) ... end` | defines an actor |
| `spawn actor(args...)` | starts an actor and returns a pid/reference |
| `send pid, message` | sends a message |
| `receive msg` | binds the next received message |
| `join pid` | waits for actor termination |
| `exit` | exits the current actor |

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

program
  let visits = spawn counter('visits')
  send visits, 'inc'
  send visits, 'inc'
  send visits, 'stop'
  join visits
end
```

Expected output:

```text
visits: 1
visits: 2
```

Actors do not share mutable objects. Current runtime behavior clones values into FIFO mailboxes. The language direction is copied, immutable, uniquely moved, or explicitly share-safe messages.

Actors can be spawned directly or selected through first-class actor-definition values. Actor handles, definitions, callables, and arrays of callables may all cross mailboxes. See [Actors and mailboxes](12-actors-and-mailboxes.md) and [Functions and callable values](functions-and-callables.md).

## Stateless workers

Use a worker when messages are independent and no persistent state is needed:

```jayotee
worker ParseLine(line)
  return parse_line(line)
end

program
  let parsers = workers(ParseLine, count: 8, capacity: 1024)
  parsers.enqueue('Ada,42')
  says parsers.status().workers
  parsers.stop()
end
```

`enqueue` returns `false` when the bounded mailbox is full or closed. Worker bodies may use immutable `let` values but cannot use actor `state`/`receive` or mutable `set` bindings. See [Stateless workers](workers.md).

## Supervisors and Jobs

Use a supervisor when one stateful actor needs lifecycle ownership. Use a bare worker pool for low-level bounded parallelism. Use a Job when callers need receipts, results, metrics, and runtime-owned pool lifecycle.

### Supervision

```jayotee
actor Once
  receive message
  says 'handled ' + message
  exit
end

program
  let supervisor = supervise Once max 3
  send supervisor, 'one'
  stop supervisor
end
```

### Worker-backed Jobs

```jayotee
worker ImportUser(message)
  return {message: message.name + ' imported'}
end

program
  let ImportUsers = Jobs.define('ImportUsers', ImportUser, count: 4, capacity: 256)

  let receipt = ImportUsers.enqueue({name: 'Ada'})
  let result = Jobs.result(ImportUsers, receipt, 1000)

  if result.ok
    says result.value.message
  else
    warn result.error
  end

  ImportUsers.stop()
end
```

The Job binds directly to the worker declaration. It provides receipts, retained results, delayed bounded retries, cancellation requests, dead letters, idempotency reuse, lifecycle metrics, optional append-only durable replay, bounded atomic journal compaction, and deterministic retry/scaling clocks. Use either fixed `count:` sizing or the complete adaptive `min_workers:`/`max_workers:`/`latency_target_ns:` trio. The timeout passed to `Jobs.result(...)` bounds the caller's wait; safe interruption of an already-running handler remains separate ownership work.

For complete examples that explain every declaration, option, receipt field, outcome field, durability rule, and metric, read [Workers and Jobs, step by step](tutorials/workers-and-jobs.md). See also [Concurrency: actors, workers, Jobs, and streams](concurrency-and-jobs.md) and [Jobs](stdlib/jobs.md).

## Result values and expected failures

Use `fail` for bugs and actor crashes. Use Result values for expected failures.

**Important calls:**

| Call | Meaning |
|---|---|
| `Result.ok(value)` | success result |
| `Result.error(message)` | failure result |
| `Result.ok?(value)` | true when success |
| `Result.error?(value)` | true when failure |
| `Result.value_or(value, default)` | unwraps success or returns default |
| `Result.message(value)` | error message |

```jayotee
import 'stdlib:Result'

program
  let cfg = Result.error('missing config')
  let ready = Result.ensure(1 + 1 == 2, 'math broke')

  says Result.value_or(cfg, 'default')
  says Result.ok?(ready)

  if Result.error?(cfg)
    warn Result.message(cfg)
  end
end
```

Expected stdout:

```text
default
true
```

Expected stderr:

```text
missing config
```

## CLI and safe process execution

For scripts, use `stdlib:Cli` instead of hand-parsing flags.

```jayotee
import 'stdlib:Cli'

program
  let args = ['serve', '--port=3072', '--verbose', '--no-cache', 'public']
  let parsed = Cli.parse(args)

  says Cli.command(args, 'help')
  says Cli.parsed_int(parsed, 'port', 3072)
  says Cli.parsed_bool(parsed, 'verbose', false)
  says Cli.parsed_bool(parsed, 'cache', true)
  says parsed.positionals.to_json
end
```

Expected output:

```text
serve
3072
true
false
["serve","public"]
```

When executing tools with user-provided values, prefer argv-shaped process execution over shell-shaped strings.

```jayotee
import 'stdlib:Process'
import 'stdlib:Text'

program
  let ran = Process.run_argv(['/bin/echo', 'hello world'])
  says ran.ok
  says Text.chomp(ran.stdout)
end
```

Expected output:

```text
true
hello world
```

## Text, regex-lite, collections, and debug helpers

The stdlib contains small batteries for common scripting work. Prefer these helpers over hand-rolled loops in user-facing examples.

```jayotee
import 'stdlib:Collections'
import 'stdlib:Text'
import 'stdlib:Debug'
import 'stdlib:Re'

program
  let names = ['Ada', 'Grace', 'Ada']
  let records = [{name: 'Ada', team: 'compiler'}, {name: 'Grace', team: 'compiler'}]

  says names.uniq.to_json
  says Collections.range(2, 5).to_json
  says names.first(nil)
  says names.includes?('Grace')
  says records.group_by_key('team').to_json
  says Text.replace('hello world', 'world', 'Jayotee')
  says Text.strip_suffix('Archive.zip', '.zip')
  says Re.matches?('^h.llo$', 'hello')
  says Debug.label('names', names.uniq)
end
```

Expected output:

```text
["Ada","Grace"]
[2,3,4]
Ada
true
{"compiler":[{"name":"Ada","team":"compiler"},{"name":"Grace","team":"compiler"}]}
hello Jayotee
archive
true
names=["Ada","Grace"]
```

`stdlib:Re` is regex-lite, not full Perl/Ruby/Python regex parity. It supports anchors, wildcard dot, simple quantifiers, scan, replace, and selected character-class/alternation behavior. Captures/backreferences/lookaround are not the portable baseline yet.

## Packages, validation, debug events, and lower-level service descriptors

This section demonstrates stdlib porcelain: readable APIs that create structured values. Normal web apps should start with [`stdlib:Web`](stdlib/web.md); this section shows lower-level package/debug/net descriptors.

**What it does:** builds a package manifest, resolves a dependency, creates a validation result, formats a debug event, and describes an HTTP service.

**Important calls:**

| Call | Arguments | Returns |
|---|---|---|
| `Packages.manifest(name, version, modules)` | string, string, array of module names | manifest object |
| `Packages.source(name, modules)` | string, array | source object |
| `Packages.with_source(manifest, source)` | manifest, source | manifest with source metadata |
| `Packages.registry(manifests)` | array of manifests | registry object |
| `Packages.dependency(name, version_req)` | string, version requirement | dependency object |
| `Packages.resolve(registry, dependency)` | registry, dependency | resolution object with a `code` field |
| `Errors.validation(field, code)` | field name, error code | validation error object |
| `Errors.validation_result(errors)` | array of validation errors | result object with an `error` field |
| `Debug.event(name, data)` | event name, object metadata | structured debug event |
| `Debug.log_line(event)` | debug event | text line |
| `Net.listener(host, port, options)` | host, port, object options | listener descriptor |
| `Net.route(method, path, handler)` | method, path, handler name | route descriptor |
| `Net.http_service(listener, routes)` | listener descriptor, array of routes | service descriptor |
| `Net.service_summary(service)` | service descriptor | object with summary fields such as `routes` |

```jayotee
import 'stdlib:Packages'
import 'stdlib:Debug'
import 'stdlib:Errors'
import 'stdlib:Net'

program
  let manifest = Packages.with_source(
    Packages.manifest('cards', '1.0.0', .cards),
    Packages.source('stdlib', .cards)
  )
  says Packages.import_path(manifest, 'cards')

  let registry = Packages.registry([manifest])
  let resolved = Packages.resolve(registry, Packages.dependency('cards', '=1.0.0'))
  says resolved.code

  let validation = Errors.validation_result([Errors.validation('name', 'required')])
  says validation.error

  let event = Debug.event('compile', {files: 3})
  says Debug.log_line(event)

  let listener = Net.listener('127.0.0.1', 3072, {concurrency: 8})
  let service = Net.http_service(listener, [Net.route('GET', '/', 'home')])
  says Net.service_summary(service).routes
end
```

Read this as a contract for application ergonomics. The package, validation, debug, and service values are ordinary Jayotee objects. The friendly API is the porcelain; lower-level details such as lockfile cache layout, diagnostic sinks, socket accept loops, TLS policy, and supervised listener workers are plumbing.

This example matters for LLVM because it forces the backend to support realistic language shapes: imports, module-qualified calls, nested calls, arrays, object literals, string fields, boxed values, indexing, and structured return values.

Production networking needs one additional step beyond descriptors. A clearer future shape would separate description from execution:

```jayotee
let service = Net.http_service(listener, routes)
let server = Net.serve(service)
```

Today, treat `Net.http_service(...)` as “describe this service,” not “start serving internet traffic.”

## Static files for service apps

The static-files layer is path-policy porcelain, not a complete HTTP server.

```jayotee
import 'stdlib:StaticFiles'

program
  write 'build/public-ok.txt', 'ok', 'w'

  let good = StaticFiles.read('build', '/public-ok.txt?cache=1')
  says good.status
  says good.body

  let blocked = StaticFiles.resolve('build', '../secret.txt')
  says blocked.status
  says blocked.reason
end
```

Expected output:

```text
ok
ok
error
unsafe-path
```

The current default rejects `..`, dotfiles, backslashes, colons, and percent-encoded input before reading. Future HTTP middleware still needs URL decoding, realpath/symlink confinement, MIME/cache/range/compression/sendfile, and actor-supervised socket integration.

## EHY templates

`stdlib:Ehy` is Jayotee's ERB-style template layer. Templates are plain text plus three tags:

| Tag | Meaning |
|---|---|
| `<% code %>` | statement/code block |
| `<%= expr %>` | interpolate expression |
| `<%# comment %>` | comment, dropped entirely |
| `-%>` | trim the newline after the tag |

```jayotee
import 'stdlib:Ehy'

program
  let t = 'Hello, <%= name %>!' + "\n" + '<% for n in [1, 2] -%>' + "\n" + 'n=<%= n %>' + "\n" + '<% end -%>' + "\n"
  print Ehy.result_with(t, {name: 'Ada'})
end
```

Expected output:

```text
Hello, Ada!
n=1
n=2
```

`Ehy.result_with(template, bindings)` turns each binding into a `let`, compiles the template to a standalone Jayotee program, runs it, and returns stdout.

## Lower-level HTTP requests, responses, and routes

`stdlib:Http` owns the reusable HTTP protocol and client foundation: request/response values, parser, serializer, URL parsing, bounded HTTP/HTTPS text requests, redirects, and tiny route matching. Plain HTTP uses `stdlib:Net`; HTTPS uses certificate-validating `stdlib:Tls`.

```jayotee
import 'stdlib:Http'

program
  let raw = 'GET /posts/42?draft=1 HTTP/1.1' + "\r\n" + 'Host: example.test' + "\r\n" + "\r\n"
  let req = Http.parse_request(raw)

  says req.method
  says req.path
  says req.params.draft
  says Http.header(req, 'Host')

  let hit = Http.route_match('/posts/:id', req.path)
  says hit.params.id

  let resp = Http.response(200, {'content-type': 'text/plain'}, 'hello')
  print Http.response_text(resp)
end
```

Expected first lines:

```text
GET
/posts/42
1
example.test
42
HTTP/1.1 200 OK
```

Requests are immutable objects with fields such as `method`, `target`, `path`, `query`, `params`, `version`, `headers`, and `body`. Header names normalize to lowercase on parse. `Http.response_text` emits CRLF line endings and an automatic `content-length`.

Client example:

```jayotee
let fetched = Http.get('https://example.com/health', {timeout_ms: 2000, max_response_bytes: 65536, max_redirects: 3})
if fetched.ok
  says fetched.value.body
end
```

`https://` validates both certificate trust and the requested hostname and never silently becomes plain TCP. High-level response bodies remain buffered text; compressed/binary archive downloads still need the streaming byte-preserving download API described by `Http.transport_capabilities()`.

## Reflect and evaluate a function interactively

Reflection and evaluation make the REPL useful for experiments without creating a second language path:

```jayotee
import 'std:Reflection'
import 'std:Eval'

fn greet(name)
  return "hello, #{name}"
end

let copy = eval(greet.source())
says copy('Jay')
says copy.function()
says copy.source_location().path
says Eval.expression('20 + 22')
```

Expected values include `hello, Jay`, `greet`, `<eval>`, and `42`. Evaluated declarations are installed in the current REPL session and run without filesystem, process, network, package, native-extension, environment, archive, or direct-I/O capabilities. Precompiled applications report `Eval.available?() == false`; they do not carry a runtime compiler. See [Evaluate source in the REPL](eval.md).

## REPL

Start the REPL:

```sh
./bin/jayotee
./bin/jayotee -i example.jyt
```

Example transcript:

```text
jayotee> let xs = .Ada
jayotee> let next = [...xs, 'next']
jayotee> says next.to_json
["Ada","next"]
jayotee> quit
```

The REPL is native, not a Ruby shim. REPL examples should be pasteable. When a tutorial block imports stdlib code, it should be covered by a REPL spec.

## Where to go next

- [Web stdlib](stdlib/web.md)
- [Vendor stdlib](stdlib/vendor.md)
- [Quick start](00-quick-start.md)
- [Language reference](13-language-reference.md)
- [Jobs stdlib](stdlib/jobs.md)
- [Building and checking programs](jayoteec.md)
- [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md)
- [Compiler pipeline](../humans/compiler-pipeline.md)

## Tutorial maintenance rules

A tutorial example is not complete unless it says what it does, explains the non-obvious calls, and shows expected output.

New examples should prefer stdlib porcelain over raw primitives unless the tutorial is teaching the primitive itself. Raw socket/file/process/actor/runtime examples belong in reference docs and primitive-focused specs.

When adding or changing a REPL-pasteable block, add or update a REPL spec. Product examples should use the default self-hosted HIR/MIR/LLVM compiler. Stage-0-only maintenance examples must be explicitly labeled as recovery or comparison tooling.


## Keeping helpers private


## Quote-heavy and multiline strings

Use `%q` for raw quote-heavy text, `%qq`/`%Q` for interpolated quote-heavy text,
and `<<~TAG` heredocs for readable command/help/HTML blocks:

```jayotee
let name = 'Ada'
says %q(both 'single' and "double" quotes)
print <<~HTML
  <h1>Hello #{name}</h1>
  <p>Readable indentation is removed.</p>
HTML
```

Single-quoted heredoc tags are raw. Heredocs preserve their final newline, so
`print` is normally preferable to `says` for a complete block. Triple-quoted
strings remain supported for compact multiline values. See
[String literals and multiline text](multiline-strings.md).

When a module needs implementation helpers, use `private fn`. When a file needs an implementation dependency that should not become part of its public import surface, use `private import`. See [Visibility and private imports](visibility-and-private-imports.md).

- [Collection method syntax](collection-method-sugar.md)
