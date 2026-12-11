# Input and output in Jayotee

Jayotee moves bytes through opaque handles and layers protocols on top. Live files, mappings, child streams, pipes, TCP connections, UDP sockets, and cancellation tokens are runtime resources—not JSON descriptors.

## Common stream operations

Construct a resource with its domain module, then import `stdlib:Io` and use receiver methods:

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Files'
import 'stdlib:Io'

let file = Files.open('build/hello.txt', 'create_read_write').value
file.write_all("hello\n")
file.seek(0, 'start')
let line = file.read_line(1024)
says Bytes.decode(line.value.data, 'utf-8')
file.close()
```

The common readable/writable/lifecycle methods include `read`, `read_exact`, `read_until`, `read_line`, `write`, `write_all`, `flush`, `close`, `closed?`, `eof?`, and `set_timeout`. Fallible operations return Results; reads carry byte data, count, and EOF metadata.

## Stateful files and mappings

Use sequential file handles for bounded-memory streams. Use `Files.map_readonly(path)` for automatic mapped-byte lifetime, or `Files.open_mapping(path)` when explicit close and capability inspection matter.

Read [Stateful files, mappings, and byte search](tutorials/stateful-io-handles.md).

## Processes, pipes, and networking

`Process.spawn` returns live child/stdin/stdout/stderr handles. `Pipes.create` returns bounded reader/writer handles. TCP connections use the common byte stream; UDP preserves datagram boundaries. `Io.select` provides portable blocking readiness. `Io.select_async` registers with one multiplexed reactor and delivers tagged Result completions to an actor.

Read [Processes, pipes, TCP, UDP, readiness, and cancellation](tutorials/processes-pipes-and-networking.md).

## Scheduling and TLS boundary

`Io.select_async` avoids blocking an actor worker. The runtime keeps one persistent kqueue registration set on Darwin/BSD, one persistent epoll registration set on Linux, and uses poll only as a fallback. Each admitted wait duplicates its descriptors, registers them once, and unregisters them before request storage is released, so closing and reusing the caller's descriptor cannot retarget an in-flight wait. Actor source may use `await handles, timeout_ms, tag`; the current mailbox turn yields and a tagged `io_completion` Result later re-enters the actor. `stdlib:Tls` uses one explicit OpenSSL provider and fail-closed certificate/hostname validation; TLS-buffered plaintext participates in readiness.

Maintainers should read [the unified I/O architecture](../humans/32-unified-io-handles-and-streams.md).

## Reactor lifetime and shutdown

The reactor is a single runtime-owned service. At process shutdown it stops admitting work, unregisters and cancels all pending waits, delivers their completion messages, joins its native thread, and only then allows actor and worker teardown to continue. Set `HEY_REACTOR_STATS=1` to print backend and registration accounting for diagnostics.
