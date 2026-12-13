# `stdlib:Tls`

`stdlib:Tls` opens certificate-validating client streams. A successful connection is an opaque `io_handle`, sharing `read`, `write_all`, timeout, readiness, and close operations with files, pipes, and TCP connections.

```jayotee
import 'stdlib:Files'
import 'stdlib:Result'
import 'stdlib:Tls'

let connected = Tls.connect('example.com', 443, {
  server_name: 'example.com',
})

if Result.ok?(connected)
  let stream = Result.value(connected)
  stream.write_all("GET / HTTP/1.0\r\nHost: example.com\r\n\r\n")
  let response = stream.read(65536)
  stream.close()
end
```

## Trust and hostname validation

`Tls.connect` never falls back to plaintext. Certificate-chain validation and DNS or IP address matching must both succeed.

Options:

- `server_name`: SNI and certificate-name validation identity; defaults to `host`.
- `ca_file`: PEM trust anchors.
- `ca_der_file`: one DER trust anchor.

Without a custom anchor, the platform TLS provider uses the system trust store.

## Native TLS on every OS

```jayotee
says Tls.available?()
says Tls.provider()         # platform provider name
says Tls.provider_version() # exact runtime provider version
```

JAyoTee uses each operating system's native TLS stack so recipients never need OpenSSL development headers installed just to build or run HTTPS apps:

- **macOS (and Apple platforms):** Uses Apple's native `Network.framework` and `Security.framework` (auto-linked into compiled binaries with zero extra linker flags).
- **Linux:** Dynamically loads the system's OpenSSL 3 runtime (`libssl.so.3` and `libcrypto.so.3`) on demand via `dlopen` — no build-time `-dev` headers required.
- **Windows:** Uses Windows' built-in Schannel TLS directly over I/O Completion Ports (IOCP).

## Readiness

The reactor checks both the transport descriptor and any buffered TLS plaintext (such as `SSL_pending` on OpenSSL), so decrypted bytes already in memory are reported readable even when the underlying socket has no new packets.
