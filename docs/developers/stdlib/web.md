# Web stdlib (`stdlib:Web`)

`stdlib:Web` is Jayotee's official web surface. Use it for normal application code:

```jayotee
import 'stdlib:Web'
```

It sits above the lower-level `stdlib:Http` parser/serializer and `stdlib:Net` listener descriptors. The design goal is a small Rails-like request/router/response layer that keeps request handling readable, pure where possible, and ready to compose with actors and Jobs.

## Why dispatch works without opening a socket

`Web.dispatch(routes, request)` takes ordinary Jayotee values and returns an ordinary response value. That lets controller and routing specs run quickly and deterministically with no port conflicts, no sleeps, and no network flakiness.

A real service still uses sockets at the boundary. Build the executable descriptor with `Web.service(routes, options)` and consume it with `Web.start(service)`; `Web.serve(routes, options)` is the convenience composition of those two operations. Most app behavior should be tested below that boundary; a smaller number of integration specs can exercise `Web.serve`/listener plumbing.


## Start a service descriptor

`Web.service` is not decorative metadata. `Web.start` validates and executes it:

```jayotee
let service = Web.service(routes, {
  host: '127.0.0.1',
  port: 3072,
  workers: 8,
})

Web.start(service)
```

For the common case, use the equivalent convenience call:

```jayotee
Web.serve(routes, {host: '127.0.0.1', port: 3072, workers: 8})
```

## Reuse an application resource within a serving worker

Set `worker_resource` to reuse a database reader, prepared statements, or another
application-owned resource across requests on the same serving worker.

```jayotee
Web.serve(routes, {
  host: '127.0.0.1',
  port: 3072,
  max_connections: 8,
  worker_resource: {open: Readers.open, close: Readers.close},
})
```

`open()` returns `Result.ok(resource)`. Read the resource in a handler as
`request.worker_resource`. Use it within the request on its serving owner. The
owner can serve multiple connections and owns its resource until it retires.
`close(resource)` runs once for each successful open, after the owner's work
finishes, and returns `Result.ok(nil)`.
Middleware that constructs a replacement request preserves `worker_resource`
for the next handler.

Set an explicit positive `max_connections` to bound the number of resources.
Owners opening or closing resources count toward the bound. Saturation or a failed
open answers HTTP 503 and closes the connection. A failed open leaves no resource
to close. Hook errors are logged and counted in the service's `failed` count. A handler
failure stays inside its request, so later requests can use the same resource.

Finite serves drain admitted connections and wait for worker cleanup before
returning. `workers` controls the number of acceptors. The lifecycle uses the
stock socket listener and the serving pool.

## Serve with a readiness backend

By default (`backend: 'auto'`), `Web.serve` runs thread-per-core shared-nothing
event loops (`readiness-event-loop`) using `io_uring` on Linux 6.0+ (falling back
automatically to `epoll` when blocked by container seccomp or older kernels),
`kqueue` on macOS and supported BSDs, and `poll` on other platforms. Set
`backend: 'poll'` (or `HEY_WEB_BACKEND=poll`) for the portable thread-per-connection
pool (`poll-worker-pool`). An explicit `io_uring`, `epoll`, or `kqueue` request
returns an error if unavailable. `worker_resource` and `handler_workers` run
directly on the same thread-per-core `readiness-event-loop` shards.

```jayotee
Web.serve(routes, {
  backend: 'auto',
  max_connections: 256,
  handler_workers: 8,
  worker_resource: {open: Readers.open, close: Readers.close},
})
```

Each shard thread owns its own event loop, connections, read/write timers, and
optional per-shard `worker_resource` (opened lazily before first dispatch and
closed cleanly on shard exit). `handler_workers` maps onto the shard worker
count (clamped to `max_connections`) for backward compatibility. A connection
sends replies in request order. Connections beyond `max_connections` or a
failed resource open answer HTTP 503 and close; a shard retries a failed
resource open on later work. Finite serves drain admitted work and wait for
shard cleanup.

## A tiny route

```jayotee
spec 'web health route'
  expect stdout "200\n{\"ok\":true,\"service\":\"sample_service\"}\n"
end

import 'stdlib:Web'

module HealthController
  fn show(request)
    return Web.json({ok: true, service: 'sample_service'})
  end
end

program
  let routes = Web.routes([
    Web.get('/health', HealthController.show)
  ])

  let response = Web.dispatch(routes, {
    method: 'GET',
    path: '/health',
    headers: {},
    body: ''
  })

  says response.status
  says response.body
end
```

Expected output:

```text
200
{"ok":true,"service":"sample_service"}
```

## Requests

A request is an immutable object:

```jayotee
{
  method: 'POST',
  path: '/sessions/session_abc/responses',
  params: {session_id: 'session_abc'},
  query: {},
  headers: {'content-type': 'application/json'},
  body: '{"card_id":"card_1"}',
  request_id: 'req_123',
  remote_addr: '203.0.113.7'
}
```

`remote_addr` is the accepted connection's numeric peer address. It is present
only on services running `Web.log_requests()` (the middleware is what arms the
per-connection `getpeername`), and absent for an in-memory `Web.dispatch`.

Common helpers:

```jayotee
Web.method(request)
Web.path(request)
Web.params(request)
Web.param(request, 'session_id')
Web.query(request)
Web.query_param(request, 'page', '1')
Web.headers(request)
Web.header(request, 'content-type')
Web.body(request)
Web.json_body(request)
Web.user(request)
```

## Responses

A response is an immutable object:

```jayotee
{status: 200, headers: {'content-type': 'application/json'}, body: '{"ok":true}'}
```

Use helpers instead of hand-building responses:

```jayotee
Web.text('hello')
Web.html('<h1>Hello</h1>')
Web.json({ok: true})
Web.created({id: 'card_1'})
Web.accepted({queued: true})
Web.bad_request({error: 'bad_request'})
Web.unauthorized({error: 'unauthorized'})
Web.forbidden({error: 'forbidden'})
Web.not_found({error: 'not_found'})
Web.conflict({error: 'conflict'})
Web.unprocessable({error: 'invalid'})
Web.server_error({error: 'server_error'})
Web.redirect('/next')
```

Render a response as HTTP text when you need to inspect or hand it to lower-level HTTP tooling:

```jayotee
let response_text = Web.response_text(Web.text('ok'))
```

## Route params and JSON bodies

```jayotee
import 'stdlib:Web'

module SessionsController
  fn show(request)
    return Web.text(Web.param(request, 'session_id'))
  end
end

module ResponsesController
  fn create(request)
    let input = Web.json_body(request)
    return Web.text(input.card_id)
  end
end

program
  let routes = Web.routes([
    Web.get('/sessions/:session_id', SessionsController.show),
    Web.post('/responses', ResponsesController.create)
  ])
end
```

A route miss returns `404`. A path match with the wrong method returns `405`.

## Files from routes

For tutorials and small apps, route to files through `Web.file(root, request_path)`. The helper delegates path safety to `stdlib:StaticFiles`, rejecting traversal/dotfile/encoded unsafe paths before reading.

```jayotee
import 'stdlib:Web'

module PublicFiles
  fn show(request)
    return Web.file('public', Web.param(request, 'name'))
  end
end

program
  let routes = Web.routes([
    Web.get('/files/:name', PublicFiles.show)
  ])
end
```

## Middleware

```jayotee
module AppMiddleware
  fn add_app_header(request)
    return {...request, headers: {...request.headers, 'x-hey-app': 'recall'}}
  end
end

let app = Web.stack([
  Web.request_id(),
  Web.recover_errors(),
  Web.secure_headers(),
  Web.max_body(1048576),
  Web.middleware('app_header', AppMiddleware.add_app_header)
], routes)
```


The stack is the value you dispatch or serve; it is not decorative configuration. This keeps the same middleware behavior in unit tests and on the live socket boundary:

```jayotee
import 'stdlib:Web'

module HealthController
  fn show(request)
    return Web.json({ok: true, request_id: request.request_id})
  end
end

program
  let routes = Web.routes([
    Web.get('/health', HealthController.show)
  ])
  let app = Web.stack([
    Web.request_id(),
    Web.recover_errors(),
    Web.secure_headers(),
    Web.max_body(1048576)
  ], routes)

  # Fast controller test without opening a socket.
  let response = Web.dispatch(app, {
    method: 'GET', path: '/health', headers: {}, body: '', params: {}
  })
  says response.status
  says response.headers['x-content-type-options']

  # Real HTTP endpoint: serve the exact same stack over TCP.
  Web.serve(app, {host: '127.0.0.1', port: 3072, workers: 4})
end
```

`Web.middleware(name, fn)` is how applications construct middleware outside the
stdlib. A custom middleware function receives the immutable request and returns
the request passed to the next layer. Use spread updates to add application
headers, authentication context, tracing data, or other request-local values.

Built-in middleware behavior:

- `Web.request_id()` adds `request_id: 'req_1'` when a request is missing one.
- `Web.recover_errors()` is kept for existing stacks; failing requests answer `500` without it (see
  "A runtime error fails only its request" below). With it, the `hey error:` line and containment warning are not printed and a
  handler the router cannot call also answers `500 server_error`.
- `Web.secure_headers()` adds conservative headers: `nosniff`, `DENY`, `no-referrer`, and `default-src 'self'`.
- `Web.max_body(bytes)` rejects oversized request bodies with `413`.
- `Web.require_json()` rejects bad JSON bodies with `400` before dispatch.
- `Web.log_requests()` writes one JSON access-log line per request to **stderr**.

### A runtime error fails only its request

Every route handler and every custom middleware runs as its own unit of work. A runtime error inside
one (`parse_int('ab')`, `fail '...'`, a missing key) stops it at the error: nothing after the error
runs, the request answers `500` with `{"error":"server_error"}`, and stderr gets the `hey error:` line
and `hey: web handler on GET /path stopped by a runtime error; answering 500`. Other requests, other
workers and the server carry on, in `Web.dispatch` and `Web.serve` alike. There is no catch form: to
answer something else for bad input, check it first (`Text.parse_int_result`, `Text.int_token?`).

Values the stopped handler had built are not released (a small leak per failed request).

While `Web.serve` runs, a watchdog logs a handler that is still running after one second:
`hey: web watchdog: handler on GET /path busy for more than 1 s (thread 12345)`, again at each
doubling, and `... finished after 3.2 s` when it ends. It only reports. `HEY_WEB_WATCHDOG_MS` sets the
threshold in milliseconds; `0` turns it off.

### `Web.log_requests()` — the access log

One JSON object per request, on **stderr**, emitted by the runtime after the
response is final. The application configures nothing: adding the middleware is
the opt-in, and everything else is an operator-level environment variable.

```json
{"timestamp":"2026-07-29T05:10:21Z","method":"POST","path":"/rooms/BQF3T7/advance",
 "status":200,"duration_ms":0,"remote_ip":"203.0.113.7","request_id":"req_1315753016546000_9",
 "host":"127.0.0.1:3798","user_agent":"curl/8.7.1","referer":"-","content_length":1253,
 "route":"POST /rooms/:code/advance","headers":{}}
```

Every line has ONE SHAPE: all thirteen keys are always present, `headers` is
always an object (possibly `{}`), and an absent value renders as `-` rather
than being omitted. Requests that never reach a handler are logged too — an
unmatched-route `404`, a `405`, an over-`max_body` `413` and a `require_json`
`400` are all produced inside the dispatcher and all appear in the log.

| Variable | Default | Meaning |
| --- | --- | --- |
| `HEY_WEB_ACCESS_LOG` | on | `0`/`false`/`off`/`no` silences the log. A disabled log costs one property read per request and parses nothing. |
| `HEY_WEB_LOG_HEADERS` | *(empty)* | Comma-separated **allowlist** of extra request headers to capture into `headers`. |
| `HEY_WEB_TRUSTED_PROXIES` | `1` | How many hops in front of this process are trusted to have appended a truthful `X-Forwarded-For` entry. |

**`authorization`, `cookie` and `set-cookie` can never be logged**, however
they are spelled and whatever `HEY_WEB_LOG_HEADERS` says. The refusal is
checked when the list is parsed and again when a line is emitted. Capture is
an allowlist rather than a blocklist because the overwhelmingly common case is
a bearer token or a session cookie, and a blocklist fails open on the next
sensitive header someone invents. **Request and response bodies are never
logged at all** — the only thing derived from a body is the response's byte
length in `content_length`.

`remote_ip` walks `X-Forwarded-For` **from the right**, taking the entry
`HEY_WEB_TRUSTED_PROXIES` positions in from the end. A proxy *appends* the
address of whoever connected to it, so the leftmost entry is whatever the
client sent; trusting it lets any caller forge an address. When the header is
absent, or when `HEY_WEB_TRUSTED_PROXIES` is `0` and the header is therefore
entirely the client's invention, `remote_ip` is the **real socket peer
address** — also available to application code as `remote_addr` on the request
value for services that run this middleware. `direct` appears only where there
is no socket at all, such as an in-memory `Web.dispatch` in a spec.

The line goes to stderr, not stdout, and that is not a style choice: a
compiled server's stdout is block-buffered with no flush on the serving path,
so a stdout access log is empty on a quiet server and truncated mid-token by
`SIGTERM`. stderr is unbuffered and is where the runtime already writes its
own `hey:` diagnostics.

## Service boundary

Use port `3072` in examples and tutorials:

```jayotee
import 'stdlib:Web'

program
  let routes = Web.routes([])

  Web.serve(routes, {
    host: '127.0.0.1',
    port: 3072,
    workers: 4,
    request_timeout_ms: 15000,
    max_body_bytes: 1048576
  })
end
```

`Web.service(routes, options)` returns a composable descriptor. `Web.serve(routes, options)` is now the live service boundary: it binds a TCP listener, accepts HTTP requests, dispatches them through the same route/controller path as `Web.dispatch`, and writes HTTP/1.1 responses.

## Jobs integration

Keep web requests small. Enqueue expensive work into a named worker-backed Job and return `202 Accepted`:

```jayotee
import 'stdlib:Web'

worker EvaluateSession(message)
  return sessions.evaluate(message.session_id)
end

module SessionsController
  fn finish(request)
    let session_id = Web.param(request, 'session_id')
    let receipt = SessionEvaluations.enqueue({session_id: session_id})

    return Web.accepted({
      ok: receipt.accepted,
      session_id: session_id,
      evaluation_status: receipt.status,
      receipt_id: receipt.id
    })
  end
end

program
  let SessionEvaluations = Jobs.define('SessionEvaluations', EvaluateSession, count: 4, capacity: 512)

  # Build routes and serve while SessionEvaluations remains in scope.
end
```

The Job owns the hidden bounded queue and worker pool. It can apply bounded delayed retries, idempotency reuse, dead letters, retained results, metrics, and explicit backpressure. Durable delivery and forced interruption of a running handler remain separate executable milestones.

## Under the hood: routes, handler references, and dispatch

This route table stores handler references as values:

```jayotee
let routes = Web.routes([
  Web.get('/health', HealthController.show)
])
```

`HealthController.show` is not called when the route table is built. The compiler stores the module-qualified function name as the handler value. `Web.dispatch(routes, request)` then:

1. scans the route descriptors in order,
2. matches method and path,
3. extracts `:params` into the request value,
4. calls the handler with that enriched request,
5. returns the handler's immutable response value.

That is why controller specs can call `Web.dispatch(...)` without sockets. It is also why handlers should stay small: parse the request, validate it, enqueue expensive work into Jobs, and return a response.

## Long-running services and concurrency

Use `Web.serve(routes, options)` as the service boundary:

```jayotee
Web.serve(routes, {
  host: '127.0.0.1',
  port: 3072,
  workers: 4,
  request_timeout_ms: 15000,
  max_body_bytes: 1048576
})
```

`Web.service(...)` remains a pure descriptor for planning and documentation. `Web.serve(...)` crosses the network boundary. By default it uses a poll-backed worker pool sized from the machine's online CPU count, so I/O can progress on multiple cores. For deterministic specs, pass an existing `listener` from `Net.listen_loopback()` and `max_requests: 1` (or another finite number) so the server returns after serving the requested traffic.

The intended concurrency model is:

- each listener worker handles lightweight request parsing and dispatch;
- request handlers remain synchronous and fast;
- slow work is explicitly pushed into `stdlib:Jobs` or actors;
- actors own shared in-memory state such as chat rooms, counters, and presence;
- Jobs own CPU-heavy or slow background work.

`stdlib:Web` does not secretly turn every request into a Job. That would make latency and ordering harder to reason about. Instead, the controller chooses when to enqueue work.

## EHY form and shared-room example

This example shows the pieces you use for a small interactive app: EHY views, a form, dynamic time, and a shared room API that can later be backed by an actor. The dispatch version is socket-free so it is easy to test. The same routes are the ones you pass to `Web.serve(...)`.

```jayotee
import 'stdlib:Web'
import 'stdlib:Ehy'
import 'stdlib:Time'

module Views
  fn layout(title, body)
    return Ehy.render_file_with('examples/templates/layout.ejyt', {title: title, body: body})
  end

  fn form()
    let form = """<form action="/hello" method="GET">
  <input name="name">
  <button>Say hello</button>
</form>"""
    return Views.layout('Hello', form)
  end

  fn hello(name, current)
    let template = """<h1>Hello <%= name %></h1>
<p>Now: <%= current %></p>"""
    return Views.layout('Hello ' + name, Ehy.result_with(template, {name: name, current: current}))
  end
end

module Room
  fn snapshot(messages)
    return {count: messages.length, messages: messages}
  end

  fn add(messages, from, text)
    return [...messages, {from: from, text: text}]
  end
end

module PeopleController
  fn form(request)
    return Web.html(Views.form())
  end

  fn hello(request)
    let name = Web.query_param(request, 'name', 'friend')
    return Web.html(Views.hello(name, Time.now_ns()))
  end
end

module RoomController
  fn show(request)
    let snapshot = Room.snapshot([])
    return Web.json(snapshot)
  end
end

module AppMiddleware
  fn add_app_context(request)
    return {...request, app_name: 'shared_room'}
  end
end

program
  let routes = Web.routes([
    Web.get('/', PeopleController.form),
    Web.get('/hello', PeopleController.hello),
    Web.get('/room', RoomController.show)
  ])

  let app = Web.stack([
    Web.request_id(),
    Web.secure_headers(),
    Web.middleware('app_context', AppMiddleware.add_app_context)
  ], routes)

  Web.serve(app, {host: '127.0.0.1', port: 3072, workers: 4})
end
```

`examples/templates/layout.ejyt`:

```html
<!doctype html>
<html>
  <head><title><%= title %></title></head>
  <body><%= body %></body>
</html>
```

For a real multi-tab chat, make `Room` an actor with one mailbox-owned message list. Each browser request sends a message to that actor: direct messages include a target user, and broadcast messages append to the shared room. The controller should only validate, send to the actor, and render the current snapshot.


## Live server smoke

Run a small app with `Web.serve` and hit it with curl:

```jayotee
import 'stdlib:Web'

module Health
  fn show(request)
    return Web.json({ok: true})
  end
end

program
  let routes = Web.routes([Web.get('/health', Health.show)])
  Web.serve(routes, {host: '127.0.0.1', port: 3072})
end
```

```sh
curl http://127.0.0.1:3072/health
```

For integration specs, use `max_requests` so the server exits:

```jayotee
let listener = Net.listen_loopback().value
Web.serve(routes, {listener: listener, max_requests: 1, workers: 2})
```

`workers` controls the accept/request worker pool. When omitted, the runtime uses the online CPU count (capped internally) rather than pinning all I/O to a single worker.

## Request execution budgets and `.jytx` views

- **30-second default request budget:** Every `Web.serve` request runs under a 30-second execution budget by default (`HEY_WEB_REQUEST_BUDGET_DEFAULT_MS = 30000`). A runaway pure-Jayotee handler unwinds cleanly at its next safepoint and returns an error response instead of wedging the server.
- **No blocking native calls in handlers:** The MIR verifier checks at compile time (`L-ACT-37`) that blocking native extensions aren't called straight inside a Web route handler; hand heavy or blocking work to a bounded `Jobs` pool instead.
- **First-class `.jytx` views:** Alongside `stdlib:Ehy` templates, you can write `.jytx` files directly and import them into controllers. The frontend compiles `.jytx` with 1:1 original source spans and content-addressed caching.
