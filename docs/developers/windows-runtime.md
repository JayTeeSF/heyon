# Windows runtime boundary

Jayotee's Windows port keeps the same compiler and managed-runtime model as Unix. The files under `runtime/hey_windows_*.c` are a small ABI boundary, not an alternate language implementation.

## Platform and process ownership

- Paths are converted to UTF-16 before Win32 calls.
- Threads, events, mutexes, files, mappings, virtual memory, child processes, pipes, and dynamic libraries remain opaque handles.
- Process stdout and stderr use distinct pipes. Command-line storage remains mutable for `CreateProcessW`.
- `Io.terminal?` asks `GetConsoleMode` on the `GetStdHandle` handle (`hey_win_standard_stream_is_console`). An MSYS2 or Cygwin pty reaches a native program as a named pipe and therefore answers false; the runtime does not sniff pipe names.

## Networking and readiness

Winsock starts once per managed runtime. Overlapped sockets are associated with one IO completion port. Cancellation uses `CancelIoEx` before handle release. Shutdown closes HTTP request/session ownership, then the completion port, then Winsock.

## HTTPS and HTTP

The v0.99.264a boundary loads `winhttp.dll` dynamically and resolves WinHTTP entry points without requiring Windows SDK headers during cross-compilation. It provides:

- the default Windows proxy configuration;
- validating TLS through the Windows system trust store;
- no certificate-ignore flags;
- asynchronous status callbacks;
- bounded streaming reads with `WinHttpReadData`;
- gzip and deflate negotiation;
- explicit request cancellation by closing the request handle;
- timeouts for resolution, connection, send, and receive phases.

Synchronous use must run inside bounded workers or Jobs. Native Windows execution and close/cancel stress remain promotion requirements; AMD64 COFF cross-compilation alone is not a native-host receipt.

## Current boundary

The platform, process, IOCP, WinHTTP, and managed-lifecycle modules cross-compile
as AMD64 COFF. Returned v0.99.286a target evidence proves a kernel32-only probe
runs, while endpoint policy denies the richer aggregate executable before
`main`. v0.99.291a executes a no-runtime-API control, then platform, process, IOCP, HTTP, and managed receipts before a lean aggregate. It continues after policy blocks, preserves the complete matrix, and correlates each attempt with available Code Integrity, AppLocker, Defender, and CrowdStrike/Falcon Application events. The first denied image and policy pattern are preserved without disabling endpoint protection.

## v0.99.265a contained cross-SDK candidate

`./bin/jayotee windows sdk --out <directory>` stages a host-specific cross toolchain with Clang, a PE linker, Clang resources, the SDK-independent Win32 modules, a Jayotee-owned PE bootstrap, a linker-produced PE image, and five AMD64 COFF objects. The regression relocates the SDK and recompiles with `PATH=/nonexistent`.

The SDK manifest deliberately reports `native_windows_execution_verified=false` and `windows_promoted=false`. Cross compilation, linking, and native Windows execution are separate receipts.

Use `test/run_windows_cross_verify.sh` rather than pasting individual test commands while a build is running.

## Native Windows promotion receipt

Cross-compilation proves object format and API declarations, but does not
promote Windows support. Generate the maintained target-host harness through
the public command below rather than invoking the PowerShell implementation
from the source tree. The harness now runs a minimal launch probe, a shared control image, isolated platform/process/IOCP/HTTP/managed receipts, and the lean aggregate. It continues after denials so identical endpoint popups can be correlated across distinct hashes and native policy logs rather than treated as component-specific by assumption.

## One-click Windows promotion bundle

Build the transferable target-host bundle with:

```sh
./bin/jayotee windows runtime-test-bundle --out "$HOME/Desktop/hey-windows-native-test-v$(./bin/jayotee --version).zip"
```

On Windows, extract the ZIP and double-click `RUN-WINDOWS-TEST.cmd`. The launcher prints every stage live, persists the same output to `windows-test.log`, installs or discovers Microsoft C++ Build Tools, initializes the x64 developer environment, compiles and executes the maintained receipt, and writes `windows-native-promotion-receipt.txt`. `./bin/jayotee windows azure-create` can create a temporary Microsoft-hosted Windows VM, copy the bundle, and open RDP. See [Install and verify Jayotee on Windows x64](windows-installation.md) for the complete local, SCP, PowerShell, and Azure instructions.
