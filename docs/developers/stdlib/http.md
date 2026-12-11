# HTTP protocol and client tutorial

Use `stdlib:Http` for HTTP request/response values, parsing, wire serialization,
URL handling, and bounded client requests. Use `stdlib:Web` to serve an
application over a live socket.

```jayotee
import 'stdlib:Http'
import 'stdlib:Result'
```

## Parse and serialize protocol values

```jayotee
let raw = "GET /status HTTP/1.1\r\nhost: example.test\r\n\r\n"
let request = Http.parse_request(raw)
says request.method
says request.path

let response = Http.response(
  200,
  {'content-type': 'text/plain'},
  'ready',
)
print Http.response_text(response)
```

`Http.parse_request` normalizes header names to lowercase.
`Http.response_text` writes HTTP/1.1 CRLF framing and adds `content-length` when
it is absent.

## Build a client request

```jayotee
let wire = Result.value(Http.request_text(
  'POST',
  'http://example.test:8080/cards',
  {'content-type': 'text/plain'},
  'hello',
))

print wire
```

The request builder adds `host`, `connection: close`, and `content-length` when
needed.

## Make a bounded HTTP request

```jayotee
let response = Http.get(
  'http://127.0.0.1:3072/health',
  {
    timeout_ms: 2000,
    max_response_bytes: 65536,
    max_redirects: 3,
  },
)

if Result.ok?(response)
  let value = Result.value(response)
  says value.status
  says value.body
else
  warn Result.code(response) + ': ' + Result.message(response)
end
```

The client uses `stdlib:Net`, bounded reads, `connection: close`, and explicit
redirect limits. It supports text-safe `http://` requests, decodes chunked
transfer framing, and parses response status, headers, and body. Every call
returns a `Result`; a transported non-2xx response is `Result.ok` with
`ok: false`, and only transport failures (`net_connect_failed`, timeouts,
oversize bodies, redirect limits) are `Result.error`.

## The Ruby Net::HTTP shapes, as options

There is one request function, `Http.request(method, url, options)`, and one
verb helper per method: `Http.get`, `post`, `put`, `patch`, `delete`, `head`.
Jayotee has no anonymous closures (it has `bind`) and no mutable request objects, so what Ruby spells as
`Net::HTTP.start { |http| ... }`, `req.basic_auth`, `req.set_form_data` and
`req.body = JSON.generate(...)` is one options record:

```jayotee
let created = Http.post('http://127.0.0.1:3072/v1/items', {
  json: {url: 'https://example.com', title: 'An item'},   # body + content-type + accept
  auth: {user: 'jt', password: 'secret'},                  # Authorization: Basic ...
  headers: {'X-Request-Id': 'abc'},                        # explicit headers always win
  timeout_ms: 2000,
})
if Http.success?(created)
  says Result.value(Http.json(created)).id
end

let search = Http.get('http://127.0.0.1:3072/v1/search', {
  query: {q: 'jayotee lang', page: 2},   # -> /v1/search?q=jayotee+lang&page=2
  accept: 'application/json',
})

let form = Http.post('http://127.0.0.1:3072/login', {form: {user: 'jt', password: 'secret'}})
let probe = Http.head('http://127.0.0.1:3072/v1/health', {})
says Result.value(probe).headers['content-length']
```

| Ruby Net::HTTP | Jayotee |
|---|---|
| `Net::HTTP.get_response(uri)` | `Http.get(url, {})` |
| `Net::HTTP.post(uri, body, headers)` | `Http.post(url, {body: body, headers: headers})` |
| `Net::HTTP.post_form(uri, params)` | `Http.post(url, {form: params})` |
| `req.body = JSON.generate(v)` | `{json: v}` |
| `req.basic_auth(user, pass)` | `{auth: {user: user, password: pass}}` |
| `uri.query = URI.encode_www_form(h)` | `{query: h}` or `Http.with_query(url, h)` |
| `URI.encode_www_form_component(s)` | `Http.url_encode(s)` |
| `res.code`, `res.body`, `res['content-type']` | `.status`, `.body`, `.headers['content-type']` |
| `res.is_a?(Net::HTTPSuccess)` | `Http.success?(result)` or `Result.value(result).ok` |
| `JSON.parse(res.body)` | `Http.json(result)` (a `Result`, `http_status` on non-2xx) |
| `Net::HTTP.start(host, port, use_ssl: true)` | `https://` URLs use `stdlib:Tls`; `tls: {...}` carries trust options |
| `res.read_body { }` streaming, `Content-Encoding: gzip`, proxies, keep-alive | not provided; `Http.download` streams large or binary bodies to a file |

A redirected `POST` follows `301`/`302`/`303` as a `GET` without its body, as
Ruby, curl and browsers do; `307`/`308` keep the method and body.

## Where Ruby reaches for a block, Jayotee passes a value

Jayotee has no anonymous closures. It has first-class named functions, `bind` for
partial application, actors for identity with serialized state, workers for
stateless replicated work, and Jobs for receipts, retries and cancellation.
Every place Net::HTTP takes a block maps to one of those, with the state made
explicit instead of captured. Everything below is measured, not described;
the last section says on which compiler lane each shape is proven today.

### Streaming a body: a reducer, not a block

`Http.stream(url, options, step, initial)` folds every body segment through
`step(state, segment)` as it arrives (chunked bodies are de-framed first) and
returns the final state in place of the body.

```jayotee
import 'stdlib:Http'
import 'stdlib:Result'

module Sink
  fn count(state, segment)
    return {segments: state.segments + 1, chars: state.chars + segment.length}
  end
  fn to_file(handle, segment)
    Files.write_all(handle, segment)
    return handle
  end
end

program
  let counted = Http.stream('http://127.0.0.1:3072/v1/export', {}, Sink.count, {segments: 0, chars: 0})
  says Result.value(counted).state.chars
end
```

Ruby's `res.read_body { |chunk| total += chunk.size }` becomes a function whose
state is a value it receives and returns. A non-2xx response is returned whole,
undelivered, so the caller decides what to do with it. For large binary files
`Http.download` streams straight to disk with checksums and atomic publish.

### Delivering segments to an actor

When the consumer has identity, a persistent connection, a progress bar, an
index being built, the step hands each segment to it and returns the pid it
was given:

```jayotee
import 'stdlib:Actor'

actor Indexer
  state seen = 0
  receive request
  set seen = seen + request.body.length
  let replied = Actor.reply(request.reply_id, seen)
end

module Sink
  fn forward(indexer, segment)
    let acked = Actor.call(indexer, segment, 5000)
    return indexer
  end
end

program
  let indexer = spawn Indexer
  let streamed = Http.stream(url, {}, Sink.forward, indexer)
  stop indexer
end
```

The actor owns the mutable state; the reducer only routes. Use `send` instead of
`Actor.call` when the producer must not wait.

### Parallel requests: Jobs, not threads

```jayotee
import 'stdlib:Http'
import 'stdlib:Result'
import 'stdlib:Jobs'

worker FetchStatus(url)
  return Result.value(Http.get(url, {timeout_ms: 2000})).status
end

program
  let Fetches = Jobs.define('Fetches', FetchStatus, count: 4, capacity: 64)
  let receipts = [Fetches.enqueue(a), Fetches.enqueue(b), Fetches.enqueue(c)]
  says Jobs.await_all(Fetches, receipts, 5000)   # [200, 404, 200]
end
```

A worker is stateless, so a pool of them is a bounded parallel fetcher with
receipts, per-caller timeouts and cancellation. Prefer this to a `Thread.new`
loop: the runtime owns the pool, and a slow endpoint cannot exhaust the process.

### A session with identity: an actor that owns the socket

Net::HTTP's `start(host, port) { |http| ... }` keeps one connection for several
requests. In Jayotee that is an actor, because a socket is process state and an actor
serializes access to it:

```jayotee
actor ApiSession(base, auth)
  state served = 0
  receive request
  let response = Http.request(request.body.method, base + request.body.path, {auth: auth, json: request.body.json})
  set served = served + 1
  let replied = Actor.reply(request.reply_id, Result.value(response))
end

program
  let api = spawn ApiSession('http://127.0.0.1:3072', {user: 'jt', password: 'secret'})
  let created = Actor.call(api, {method: 'POST', path: '/v1/items', json: {title: 'x'}}, 5000)
  let listed = Actor.call(api, {method: 'GET', path: '/v1/items', json: nil}, 5000)
  stop api
end
```

Today the client opens one connection per request (`connection: close`), so the
session actor buys serialized configuration and identity, not keep-alive.
Keep-alive and pooling belong inside this actor when they arrive; the calling
code will not change.

### Pipelines of callables

Middleware is an array of functions applied in order; configuration is bound
ahead of time:

```jayotee
fn with_header(name, value, options)
  return {...options, headers: {...http_option_value(options, 'headers', {}), name: value}}
end

fn apply_all(options, stages, index = 0)
  if index == stages.length
    return options
  end
  return apply_all(stages[index](options), stages, index + 1)
end

let stages = [bind(with_header, 'X-Request-Id', 'abc'), bind(with_header, 'Accept', 'application/json')]
let response = Http.get(url, apply_all({}, stages))
```

### Native compilation and RFC 9112 parsing

`stdlib:Http` is written in pure Jayotee — including its RFC 9112 HTTP/1.1 parser helpers — and compiles directly through `MIR-SSA -> LLVM SSA` alongside your program over the cached ThinLTO OS `PAL` (`stdlib:Net` sockets and native OS `stdlib:Tls`: Apple `Network.framework` on macOS, runtime `dlopen` OpenSSL 3 on Linux, and native Schannel on Windows). Stand-alone binaries built with `jayotee build` carry only the reachable HTTP client code and need no Jayotee toolchain or OpenSSL `-dev` headers installed on the target host.

## HTTPS and binary downloads

`Http.request` and `Http.get` use `stdlib:Tls` for validated `https://` text responses. For large or binary artifacts, use `Http.download`:

```jayotee
let downloaded = Http.download(
  'https://example.com/Archive.zip',
  'downloads/Archive.zip',
  {
    timeout_ms: 30000,
    max_redirects: 5,
    max_bytes: 2.gibibytes,
    expected_sha256: expected_digest,
  },
)

if downloaded.ok
  says downloaded.value['bytes']
  says downloaded.value.sha256
end
```

The downloader preserves arbitrary bytes, follows bounded redirects, decodes chunked transfer framing, enforces byte limits, hashes while streaming, syncs a staging file, and atomically renames it into place. Failed or checksum-mismatched downloads never publish the destination.

```jayotee
let capabilities = Http.transport_capabilities()
says capabilities.https
says capabilities.binary_bytes
says capabilities.curl_replacement_ready # true
```

Higher-level retry policy, application client wrappers, CLI presentation, and
server conveniences may remain in independently released packages. Core programs
must not depend on a third-party package to obtain the protocol and transport
foundation needed by the compiler/package manager itself.
