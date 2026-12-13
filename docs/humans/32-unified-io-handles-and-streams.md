# Unified I/O handles, streams, mappings, and actor suspension

## Corrected v0.99.226a status

The portable **blocking** handle layer is implemented on one opaque,
reference-counted `io_handle` runtime kind. Live operating-system resources are
never represented by JSON descriptors.

Implemented constructors and resource kinds:

- `Files.open(path, mode)` for stateful files;
- `Files.open_mapping(path)` for explicit read-only mapping lifetimes;
- `Files.map_readonly(path)` for automatic-lifetime mapped `Bytes`;
- `Process.spawn(args, options)` with live child/stdin/stdout/stderr handles;
- `Pipes.create(capacity)` with bounded reader/writer handles;
- `Net.listen`, `Net.connect`, and `Net.accept` for TCP;
- `Net.bind_udp` for datagrams;
- `Io.cancel_token` for readiness wake-up cancellation.

The common operations live in `stdlib:Io` and are also available as receiver
methods on compatible handles:

```jayotee
import 'stdlib:Files'
import 'stdlib:Io'

let file = Files.open('events.log', 'read').value
let first = file.read(64.kibibytes)
let line = file.read_line(1.mebibyte)
let framed = file.read_until(10, 1.mebibyte) # newline byte
file.seek(0, 'start')
says file.tell().value
says file.capabilities().value
file.close()
```

`read`, `read_exact`, `read_until`, and `read_line` return Results whose value
contains `{data, count, eof}` plus operation-specific metadata. Empty bytes are
valid data, not an error sentinel.

## Explicit mapping lifetime

```jayotee
let opened = Files.open_mapping(path)
let mapping = opened.value
let shard = mapping.mapping_slice(start, finish).value
says mapping.capabilities().value.kind # mapping
mapping.close()

# Existing retained byte views remain valid after close.
consume(shard)

# Close prevents creation of new views.
says mapping.mapping_slice(0, 1).ok # false
```

A mapping handle owns one retained mapped backing. `close` prevents new views
and releases the handle's reference; physical unmapping occurs after the last
retained `Bytes` view is released. The concise `Files.map_readonly` form remains
appropriate when explicit close is unnecessary.

## Capabilities

`Io.capabilities(handle)` reports the actual resource contract:

- `readable`;
- `writable`;
- `seekable`;
- `closable`;
- `pollable`;
- `deadline_aware`;
- `closed`;
- resource `kind`.

Files and mappings are not reactor deadline-aware. TCP, TLS, pipes, child streams, listeners, and cancellation handles are pollable. Blocking `Io.select` still occupies its calling OS thread; `Io.select_async` and actor-source `await` register with the multiplexed reactor instead.

## Process, pipe, TCP, and UDP ownership

Child stdio, independent pipes, files, and TCP connections use the same
`Io.read`, `read_exact`, `read_until`, `read_line`, `write`, `write_all`,
`flush`, `set_timeout`, `close`, `eof?`, and `closed?` semantics. Construction
and specialized controls remain in domain modules.

UDP is intentionally datagram-oriented and uses `Net.send_to`/`recv_from`
rather than pretending to be a sequential stream.

## MIR and LLVM boundary

Source methods lower to ordinary module calls and then to a small compiler-owned runtime
ABI. The compiler does not recognize applications or protocols. LLVM cannot
optimize a kernel syscall, but it can optimize the surrounding JAyoTee control flow
when handles, byte views, offsets, lengths, ownership, and Result tags remain
explicit.

The desired long-term MIR vocabulary is:

```text
Io.open / Io.map / Io.spawn / Io.connect / Io.accept
Io.read / Io.read_at / Io.write / Io.seek / Io.flush / Io.close
Io.poll / Io.cancel
```

The current ABI is still represented by stable runtime facade calls; future
slices should consolidate them without changing observable semantics.

## Chunk isolation for compiler-world proof

The LLVM/MIR world runner uses one process per bounded source chunk, with shared
content-addressed compiler/parser/runtime caches. Per-source isolation was
rejected because it made cold closure proofs impractically slow. Chunk-level
isolation still bounds retained compiler state around large imported units.

## Implemented scheduler and transport slices

### Callable and actor values

Functions, bound callable environments, and actor definitions are real owned values. Generated program dispatchers preserve the direct-call fast path while allowing callbacks and actor targets to survive arrays, objects, messages, and Jobs payloads.

### Actor-suspending reactor

- kqueue on Darwin/BSD;
- epoll on Linux;
- poll fallback;
- deadlines, cancellation, and close-safe descriptor duplication;
- explicit `Io.select_async`;
- actor-native `await handles, timeout_ms, tag`;
- automatic lightweight worker-pool scheduling for native-C actors containing `await`;
- mailbox re-entry through tagged `io_completion` Results.

Direct LLVM actors execute as mailbox steps on the shared runtime-managed OS-thread pool. Per-worker ready queues and stealing are implemented. Stateless worker pools reuse that scheduler while draining a separate bounded work mailbox. Jobs and stream stages will own higher-level retries, scaling, ordering, and backpressure. The next measured scheduler work profiles registry, mailbox, allocation, ownership, and boxed-value costs before another scheduling redesign; persistent OS readiness registrations remain a later reactor milestone.

### Portable TLS and HTTPS

Darwin and Linux use one explicit OpenSSL provider ABI. TLS validates certificate chains and DNS/IP identities by default, participates in readiness including `SSL_pending`, and supports byte-preserving bounded, checksum-aware, atomically published HTTP/HTTPS downloads.

## Process capture and pipe pressure

`Process.run_argv`, `Process.run_env_argv`, and `Process.run_argv_timeout` now
share one process-group-aware capture loop. It drains stdout and stderr
concurrently with nonblocking reads while polling child status. Ordinary command
results include both `stdout` and `stderr`; diagnostics are data, not inherited
terminal side effects. This prevents the classic deadlock where a child fills
stderr while the parent blocks reading stdout. Spec 934 and
`test/regression_process_dual_pipe_capture.sh` push both pipes beyond their
normal capacity and keep the regression externally bounded.
