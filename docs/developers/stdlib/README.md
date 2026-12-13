# JAyoTee standard library

JAyoTee's standard library (`stdlib/*.jyt`) is written in pure JAyoTee and compiled straight through `MIR-SSA -> LLVM SSA` over the cached ThinLTO Operating System Platform Abstraction Layer (`PAL`, `pal.bc`). Bare imports introduce a module namespace; public stdlib modules are also reachable by qualified name out of the box:

```jayotee
import 'stdlib:Json'
import 'stdlib:Web'

let value = Json.parse(source)
let response = Web.json({ok: true})
```

Receiver or unqualified forms are adopted explicitly with `exposing:` and may be narrowed with `forms:`.

## Curated public guides

| Module | Purpose | Guide |
|---|---|---|
| `stdlib:Collections`, `stdlib:Iteration`, and `stdlib:Map` | immutable sequences, sorting, and single-probe `Map.increment` / `Map.update` | [Collections](collections.md) |
| `stdlib:Result` | shared `{ok, value, code, error}` value contract | [Result values](result.md) |
| `stdlib:Files` and `stdlib:Io` | paths, atomic writes, handles, `map_readonly`, and `read_bytes_at` | [Files](files.md) |
| `stdlib:Bytes`, `stdlib:Binary`, and `stdlib:Bits` | zero-copy byte slices, line/number slice parsers, endian word reads, and 64-bit bit intrinsics | [Bytes and binary scanning](bytes.md) |
| `stdlib:Process`, `stdlib:Cli`, and `stdlib:Env` | bounded argv processes, typed flag schemas, and environment | [Processes and CLI](process-cli.md) |
| `stdlib:Http` | pure-JAyoTee HTTP/1.1 framing, URLs, and bounded HTTP/HTTPS clients | [HTTP](http.md) |
| `stdlib:Web` | routes, immutable requests/responses, middleware, and live serving | [Web](web.md) |
| `stdlib:Docs` and `stdlib:Markdown` | curated Markdown-to-HTML publication and link verification | [Documentation publishing](docs.md) |

Pure-JAyoTee compression and archive modules (`stdlib:Deflate`, `Zlib`, `Gzip`, `Xz`, `Zstd`, `Tar`, `Compress`, `Archive`) ship with zero external C codec libraries. `Jobs`, workers, actors, and streams are covered in [Concurrency and Jobs](../concurrency-and-jobs.md), text and literals in the [language reference](../13-language-reference.md), and hot-loop idioms in [Idiomatic speed and `--warn-boxed`](../idiomatic-speed-and-warn-boxed.md).

## Public contract

- Every stdlib module declares an explicit `exposes` surface and supported call forms.
- Bare imports never inject unqualified names or receiver methods into lexical scope.
- APIs return immutable values or opaque capabilities with explicit lifecycle operations.
- Fallible I/O and parsing boundaries use `stdlib:Result`.
- `stdlib/*.jyt` owns codecs, data formats, protocols, and policy; the C OS `PAL` owns only kernel syscalls, actor scheduling, and slab/region memory.

Query individual signatures from the terminal with `./bin/jayotee doc SYMBOL`.
