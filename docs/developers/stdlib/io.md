# `stdlib:Io`

`stdlib:Io` is the common operation surface for opaque byte-oriented handles. Construct resources with `stdlib:Files`, `stdlib:Process`, `stdlib:Pipes`, or `stdlib:Net`, then use receiver methods where the handle advertises the required capability.

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Files'
import 'stdlib:Io'

let file = Files.open('build/data.txt', 'create_read_write').value
file.write_all('hello')
file.seek(0, 'start')
let read = file.read_exact(5)
says Bytes.decode(read.value.data, 'utf-8')
file.close()
```

Available operations:

- `Io.read`, `read_exact`, `read_until`, `read_line`;
- `Io.write`, `write_all`, `flush`;
- `Io.close`, `closed?`, `eof?`, `set_timeout`;
- `Io.seek`, `tell`, `read_at`, `write_at`, `truncate`, `sync` for files;
- `Io.mapping_bytes`, `mapping_slice` for explicit mapping handles;
- `Io.capabilities`;
- blocking `Io.select`, `cancel_token`, and `cancel`;
- nonblocking `Io.select_async(handles, timeout_ms, watcher, tag)`;
- `Io.reactor_backend()` for diagnostics;
- `Io.terminal?(stream)` for `stdin()`, `stdout()`, and `stderr()`.

`Io.terminal?` answers a Bool: true only when that standard stream is attached to an interactive terminal. A redirected stream or a pipe answers false, and so does a target with no console (a browser profile, or an app with no attached terminal). Any other argument is a runtime error.

```jayotee
if Io.terminal?(stdin())
  says 'Continue? [y/N]'
end
```

POSIX targets ask `isatty`; Windows asks the console mode of the standard handle. Known limit on Windows: an MSYS2 or Cygwin terminal (mintty) hands a native program a named pipe rather than a console, so `Io.terminal?` answers false there; Windows Terminal, conhost, and ConPTY-backed terminals answer true.

All fallible operations return Result values. Read Results carry `{data, count, eof}` plus operation-specific metadata.

`Io.select` occupies the invoking OS thread. `Io.select_async` instead registers duplicated descriptors with one multiplexed runtime reactor and returns a Result containing `{id, cancel_token}`. The watcher later receives `{kind: 'io_completion', request_id, tag, result}`. Timeout and cancellation are Results, not magic empty reads.

The reactor keeps one persistent `kqueue` registration set on Darwin/BSD, one persistent `epoll` registration set on Linux, and uses `poll` only as a fallback. Duplicated request descriptors are registered once and unregistered before their request storage is freed. Inside an actor, `await handles, timeout_ms, tag` registers readiness and yields the current lightweight actor; completion arrives as a tagged `io_completion` mailbox message through the direct-LLVM product runtime.

See [Stateful files and mappings](../tutorials/stateful-io-handles.md) and [Processes and networking](../tutorials/processes-pipes-and-networking.md).

Set `HEY_REACTOR_STATS=1` to emit shutdown accounting. A healthy completed process reports `active_registrations: 0` and matching `register_calls`/`unregister_calls`.
