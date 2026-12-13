# Processes, pipes, TCP, UDP, readiness, and cancellation

Files, child-process streams, in-process pipes, and TCP connections share the same opaque stream-handle operations from `stdlib:Io`. UDP remains datagram-oriented.

```text
                     common stream operations
                               |
          +--------------------+--------------------+
          |                    |                    |
       file handle         process pipe         TCP connection
          |
     positioned I/O

UDP sockets preserve datagram boundaries.
```

## Live child processes

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Io'
import 'stdlib:Process'

let spawned = Process.spawn(['/bin/cat'], {})

if spawned.ok
  let child = spawned.value.child
  let input = spawned.value.stdin
  let output = spawned.value.stdout
  let errors = spawned.value.stderr

  input.write_all("Hello from JAyoTee\n")
  input.close()

  let response = output.read_exact(15)
  if response.ok
    says Bytes.decode(response.value.data, 'utf-8')
  end

  let status = Process.wait(child, 5000)
  says status.ok

  output.close()
  errors.close()
end
```

`Process.spawn` does not invoke a shell. It returns immediately with a child handle and live stdin/stdout/stderr handles.

Process controls are:

```jayotee
Process.poll(child)
Process.wait(child, 5000)
Process.terminate(child)
Process.kill(child)
Process.pid(child)
```

## Bounded capture

Use `Process.run_argv_timeout` when a convenience capture-and-wait call needs a hard deadline.

```jayotee
let result = Process.run_argv_timeout([
  '/usr/bin/printf', 'hello'
], 5000)
```

Timed and untimed argv execution drain stdout and stderr concurrently. This avoids deadlock when either pipe fills. The timeout owns the child process group and escalates termination when required.

## Independent bounded pipes

```jayotee
import 'stdlib:Pipes'

let pipe = Pipes.create(1.mebibyte).value
let reader = pipe.reader
let writer = pipe.writer

writer.write_all('payload')
writer.close()

let received = reader.read_exact(7)
if received.ok
  says Bytes.decode(received.value.data, 'utf-8')
end

reader.close()
```

Closing every writer delivers EOF to readers. Bounded buffering provides backpressure.

## TCP listener and client

```jayotee
import 'stdlib:Net'

actor echo_server(listener)
  receive start
    let accepted = Net.accept(listener, 5000)
    let connection = accepted.value.connection
    let request = connection.read_exact(4)
    connection.write_all(request.value.data)
    connection.close()
    exit
end

program
  let listening = Net.listen('127.0.0.1', 0, {})
  let listener = listening.value.listener
  let port = listening.value.local_address.port

  let server = spawn echo_server(listener)
  send server, 'start'

  let connection = Net.connect('127.0.0.1', port, {}).value
  Net.set_nodelay(connection, true)
  connection.write_all('ping')

  let response = connection.read_exact(4)
  says Bytes.decode(response.value.data, 'utf-8')

  says Net.address(connection, 'local').value.port
  says Net.address(connection, 'peer').value.port

  Net.shutdown(connection, 'both')
  connection.close()
  join server
  listener.close()
end
```

A listen port of `0` asks the operating system to select an available port.

## UDP datagrams

```jayotee
let bound = Net.bind_udp('127.0.0.1', 0)
let socket = bound.value.socket
let port = bound.value.local_address.port

Net.send_to(socket, 'hello', '127.0.0.1', port)
let packet = Net.recv_from(socket, 65535, 5000)

if packet.ok
  says Bytes.decode(packet.value.data, 'utf-8')
  says packet.value.address.host
  says packet.value.address.port
end

socket.close()
```

UDP preserves message boundaries and therefore does not pretend to be a sequential stream.

## Blocking readiness selection

```jayotee
let selected = Io.select([listener, connection], 5000)

if selected.ok
  says selected.value.count
  says selected.value.timed_out

  for ready in selected.value.ready
    says ready.index
    says ready.readable
    says ready.writable
    says ready.error
  end
end
```

Each ready record includes the input index, retained handle, and readable/writable/error flags.

## Cancellation wake-up handles

```jayotee
let token = Io.cancel_token().value
Io.cancel(token)

let selected = Io.select([token], 5000)
says selected.value.count
says selected.value.timed_out

token.close()
```

A token can wake a thread blocked in `Io.select` without continuously polling application state.

## Scheduler-safe asynchronous readiness

`Io.select_async` registers one or more handles with a single multiplexing runtime reactor and returns immediately:

```jayotee
actor readiness_sink
  receive message
  if message.result.ok
    says message.tag
    says message.result.value['count']
  else
    says message.result.code
  end
  exit
end

program
  let sink = spawn readiness_sink
  let request = Io.select_async([connection], 5000, sink, 'connection-ready')

  # Later, when readiness, timeout, or cancellation wins, sink receives:
  # {kind: 'io_completion', request_id: ..., tag: ..., result: Result}

  # Cancel an outstanding request explicitly:
  Io.cancel(request.value.cancel_token)
end
```

The runtime duplicates registered descriptors and installs each duplicate once in a persistent epoll/kqueue set, so closing the original handle cannot cause descriptor-reuse corruption inside the wait. Deadlines and cancellation are resolved by the reactor, and completion is delivered as an actor message rather than blocking an actor scheduler worker.

The implemented architecture is:

```text
JAyoTee actor
    |
    | await handles, timeout_ms, tag
    v
single runtime reactor registration
    |
    +---- Darwin/BSD: kqueue
    +---- Linux: epoll
    +---- fallback: poll
    |
I/O becomes ready / times out / is cancelled
    |
    v
deliver tagged io_completion Result to the actor mailbox
```

## Actor-native source `await`

Inside an actor, `await` registers a readiness operation and ends the current mailbox turn without blocking a scheduler worker:

```jayotee
actor reader(connection)
  receive message
    if message.kind == 'begin'
      await [connection], 5000, 'request-ready'
    else
      if message.kind == 'io_completion' and message.tag == 'request-ready'
        let request = connection.read(4096)
        # Process the ready stream, then await again or exit.
        exit
      end
    end
  end
end
```

The syntax is:

```text
await <handles>, <timeout_ms>, <tag>
```

An actor containing `await` is automatically placed on the native lightweight worker pool. The runtime later sends an `io_completion` message containing `kind`, `request_id`, `tag`, and `result`. This is actor/mailbox re-entry, not a hidden lexical continuation: locals from the completed mailbox turn do not survive unless stored in actor state or included in the tag/message.

The product compiler lowers the same source and completion semantics to pooled direct-LLVM actor steps. Each completion re-enters through the actor mailbox.

`Io.select` remains the simple blocking API. `Io.select_async` remains the explicit registration API used when another actor should receive completion. TLS readiness also recognizes plaintext already buffered inside OpenSSL.

See [`stdlib:Io`](../stdlib/io.md), [`stdlib:Tls`](../stdlib/tls.md), [`stdlib:Process`](../stdlib/process-cli.md), and [stateful files and mappings](stateful-io-handles.md).

### Shutdown ownership

Runtime shutdown first stops reactor admission, unregisters and cancels every pending request, delivers cancellation completions, and joins the reactor thread. Managed actors and workers are drained afterward. This ordering prevents event userdata, duplicated descriptors, or completion messages from outliving their owners.
