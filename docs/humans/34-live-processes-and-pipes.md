# Live child processes and pipe streams (v0.99.226a)

v0.99.226a extends the opaque `io_handle` introduced for files to live child
processes and byte pipes. `Process.spawn` never invokes a shell and returns a
Result containing four live handles:

```jayotee
let started = Process.spawn(['/usr/bin/sed', 's/Ada/Grace/'], {})
let child = started.value.child
let input = started.value.stdin
let output = started.value.stdout
let errors = started.value.stderr

Files.write_all(input, 'Hello Ada\n')
Files.close(input)
let reply = Streams.read(output, 64.kibibytes)
let status = Process.wait(child, 5.seconds)
```

`stdin`, `stdout`, `stderr`, and `Pipes.create(...).value.reader/writer` use the
same common `stdlib:Io`/receiver operations as file handles. The older `files.*` module forms remain compatibility aliases.

Child controls are `Process.wait`, `poll`, `terminate`, `kill`, and `pid`.
Capture-all `run_argv` remains convenience porcelain, not the only process API.

This slice does not yet provide reactor-backed actor suspension. A blocking
stream operation still occupies its calling OS thread. v0.99.226a owns
readiness, cancellation, UDP/TCP normalization, and the TLS boundary.
