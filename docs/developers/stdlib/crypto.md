# Cryptographic digest tutorial

Use `stdlib:Crypto` for SHA-256 checksums used by packages and distributions:

```jayotee
import 'stdlib:Crypto'

let digest = Crypto.sha256_text('hello')
says digest
```

Hash file bytes when verifying a downloaded archive or installed module:

```jayotee
let digest = Crypto.sha256_file('dist/example.zip')
says digest
```

A digest proves byte identity, not publisher identity. Package verification combines archive, manifest, canonical-content, and per-file hashes with an explicit lockfile.


## Large files

`Crypto.sha256_file(path)` reads through a fixed 1 MiB buffer and delegates SHA-256 compression to OpenSSL EVP. Memory use is independent of file size, and the returned digest is identical to `sha256sum`/`shasum -a 256`. Text hashing retains JAyoTee's portable deterministic implementation.

```jayotee
let digest = Result.value(Crypto.sha256_file('dist/jayotee-linux-x64.tar.gz'))
says digest
```


## Secure random bytes, password-derived keys, and authenticated encryption

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Crypto'

let salt = Crypto.random_bytes(16).value
let key = Crypto.scrypt(passphrase, salt).value
let aad = Bytes.from_text('vault:v1:item-7:password:1700000000000', 'utf8')
let sealed = Crypto.encrypt(key, Bytes.from_text(secret, 'utf8'), aad).value
let opened = Crypto.decrypt(key, sealed.nonce, sealed.ciphertext, sealed.tag, aad)
```

`Crypto.random_bytes(count)` uses the platform OpenSSL CSPRNG and returns a
`Result<bytes>`. `Crypto.scrypt(passphrase, salt)` derives a 32-byte key
with scrypt using maintained parameters `N=32768`, `r=8`, `p=1`, and a 64 MiB
memory ceiling. Salt values must contain at least 16 random bytes.

`Crypto.encrypt` and `Crypto.decrypt` use AES-256-GCM with a fresh 96-bit nonce,
a 128-bit authentication tag, and caller-supplied associated data. Bind stable
identity and revision metadata into the associated data so ciphertext cannot be
silently moved between vaults, records, fields, or revisions. Authentication
failure returns the `crypto_authentication_failed` result code and never returns
unauthenticated plaintext.

Use `Crypto.constant_time_equal?` for secret byte comparisons. These APIs are
byte-oriented so applications choose explicit text encodings and cannot
accidentally encrypt an implicit platform representation.

## Redacted secrets and constant-time comparison (`stdlib:Secret`)

Wrap API keys, session tokens, and passwords in `stdlib:Secret` so they never leak into `to_s`, logs, or `Json.encode` output:

```jayotee
import 'stdlib:Secret'

let expected = Secret.new('token-from-vault')
let supplied = Secret.new('token-from-header')

says expected                      # redacted; never prints the raw value
if Secret.equal?(expected, supplied)
  says 'authorized'
end
```

Always compare wrapped secrets with `Secret.equal?(a, b)`, which runs in constant time and avoids timing leaks. Comparing a `Secret` with `==` or `!=` triggers the compiler's `[secret_equality]` warning. To audit an entire directory or CI build for unsafe secret comparisons, run:

```sh
./bin/jayotee tools/jyt_secret_lint.jyt src/
```
