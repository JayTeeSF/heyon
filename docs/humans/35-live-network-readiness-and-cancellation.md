# Live network, readiness, and cancellation handles

v0.99.226a completes the portable live-I/O handle slice above stateful files and
child-process pipes. These are executable opaque handles, not JSON descriptors.

## TCP

```jayotee
import 'stdlib:Files'
import 'stdlib:Net'

let listening = Net.listen('127.0.0.1', 0, {})
let listener = listening.value.listener
let port = listening.value.local_address.port

let connected = Net.connect('127.0.0.1', port, {})
let client = connected.value
let accepted = Net.accept(listener, 1000)
let server = accepted.value.connection

Files.write_all(client, 'ping')
let request = Streams.read_exact(server, 4)
Files.write_all(server, request.value.data)
```

Connections share the same `Files.read`, `Files.read_exact`, `Files.write`,
`Files.write_all`, `Files.set_timeout`, and `Files.close` operations as files and
pipes. TCP-specific controls are `Net.shutdown`, `Net.address`, and
`Net.set_nodelay`.

## UDP

```jayotee
let bound = Net.bind_udp('127.0.0.1', 0)
let socket = bound.value.socket
let port = bound.value.local_address.port

Net.send_to(socket, 'hello', '127.0.0.1', port)
let packet = Net.recv_from(socket, 65535, 1000)
```

UDP remains datagram-oriented; it deliberately does not implement the sequential
stream read/write contract.

## Readiness and cancellation

```jayotee
import 'stdlib:Io'

let token = Io.cancel_token().value
Io.cancel(token)
let ready = Io.select([token], 1000)
```

Blocking `Io.select` remains available. The shared runtime reactor uses kqueue on Darwin/BSD, epoll on Linux, and poll only as a portability fallback. `Io.select_async` registers a wait and sends a tagged Result to an actor without blocking a scheduler worker. Registered descriptors are duplicated to prevent close/reuse races, and TLS readiness checks decrypted bytes already buffered by OpenSSL.

Inside an actor, source-level await is now implemented:

```jayotee
actor reader(connection)
  receive message
    if message.kind == 'begin'
      await [connection], 5000, 'request-ready'
    else
      if message.kind == 'io_completion' and message.tag == 'request-ready'
        let request = connection.read(4096)
        exit
      end
    end
  end
end
```

Actors containing `await` run on the shared lightweight worker pool. The current mailbox turn yields after registration and later re-enters through an `io_completion` message; lexical locals do not survive unless stored in actor state or encoded in the tag/message.

## Current evidence and remaining work

Product regressions compile reactor and await sources through the fixed-point LLVM-hosted compiler and execute direct LLVM output. A private Stage-0 recovery smoke may reproduce MIR while that seed remains, but it is not a product lane. Certificate-validating OpenSSL TLS and HTTPS downloads share the same handle/readiness model on Darwin and Linux.

Direct-LLVM actors already run on the managed pool. Remaining work is to retain kqueue/epoll registrations persistently, stress thousands of concurrent waits/cancellations/closes, and let Jobs and streams build higher-level I/O workflows over actors/workers without adding public channels or a separate promise/task model.
