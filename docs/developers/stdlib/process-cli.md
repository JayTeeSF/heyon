# Processes, command-line arguments, and environment

Use `stdlib:Process`, `stdlib:Cli`, and `stdlib:Env` for JAyoTee-native command tools.

```jayotee
import 'stdlib:Cli'
import 'stdlib:Env'
import 'stdlib:Process'
```

## Arguments and environment

```jayotee
let args = Cli.args()
says args.length
says Env.default('HOME', '')
if Env.has?('APP_MODE')
  says Env.fetch('APP_MODE')
end
says Env.cwd()
says Env.os()
says Env.arch()
```

Use `Env.has?(name)` and `Env.fetch(name)` when a missing variable should be handled explicitly instead of falling back silently. Use `Cli.missing_value(args, name)` before expensive work when an option requires a value.

## Direct argv execution

```jayotee
let result = Process.run_argv(['git', '--version'])
says result.ok
says result.stdout
says result.stderr
```

Prefer argument arrays over shell command strings. Timed and untimed argv capture drain stdout and stderr concurrently.
The runtime also preserves exit status when a parent launcher inherited an auto-reaping `SIGCHLD` disposition; complete output is never treated as a substitute for a waitable child status.
Portable process tests should invoke a generated repository-owned child executable by exact path rather than assuming `true`, `env`, a shell, or another operating-system command exists.

## Hard deadlines

```jayotee
let result = Process.run_argv_timeout([
  '/usr/bin/tool', '--check', 'input.txt'
], 30_000)

if result.timed_out
  fail 'tool exceeded 30 seconds'
end
```

The timeout owns the child process group and escalates termination when needed.

## Live child handles

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Io' \
  exposing: [write_all, close, read_exact] \
  forms: [:dotted]

let spawned = Process.spawn(['/bin/cat'], {})
let child = spawned.value.child
let input = spawned.value.stdin
let output = spawned.value.stdout

input.write_all('hello')
input.close()

let response = output.read_exact(5)
says Bytes.decode(response.value.data, 'utf-8')
says Process.wait(child, 5000).ok

output.close()
spawned.value.stderr.close()
```

Controls include `Process.poll`, `wait`, `terminate`, `kill`, and `pid`.

Live process and stream handles use explicit lifecycle operations and bounded waits; they are opaque capabilities, not serializable values.

## Replace the current process

`Process.exec_env_argv(env, args)` replaces the current process, preserves stdin/stdout/stderr, overlays the supplied environment, and never returns on success. It is intended for launchers that have already prepared a native executable. Use `Process.run_env_argv` when output capture and an explicit result object are required.

## Graceful shutdown on `SIGTERM`

Long-running services and workers can catch `SIGTERM` without risking unsafe signal-handler code:

```jayotee
Process.install_sigterm_handler()

while !Process.sigterm_requested?()
  # handle next batch of work
end

Process.restore_sigterm_handler()
```

`Process.install_sigterm_handler()` records incoming `SIGTERM` signals in an atomic flag you poll with `Process.sigterm_requested?()`, reset with `Process.clear_sigterm()`, and release with `Process.restore_sigterm_handler()`. `Distributed` wires this automatically for `JobsCluster` graceful draining.

