# The runtime boundary: pure-Heyon stdlib over a thin C OS PAL

A self-hosted compiler means parsing, name resolution, type inference (`HeyHirInference`), Static Single Assignment (`MIR-SSA`) optimization, lifetime planning (`HeyMirOwnership`), verification (`HeyMirVerify`), and LLVM emission (`HeyMirLlvm`) are all written in Heyon. Compiled Heyon binaries still link a thin C **Operating System Platform Abstraction Layer (`PAL`)** for kernel syscalls, M:N actor scheduling, and raw slab memory—and nothing above that line.

```text
User .hey + pure-Heyon stdlib/*.hey
        |
        v
Heyon 8-stage compiler (MIR-SSA -> HeyMirVerify -> HeyMirLlvm)
        |
        v
LLVM SSA (.ll: i64, double, 16B HeyStr, 63b InlineInt, !alias.scope/!noalias, !prof, !llvm.loop)
        |  cross-language inlining (-flto=thin)
        v
Cached ThinLTO OS PAL bitcode (libhey_rt_thinlto.a) -> native executable
```

## Why moving standard library code from C into MIR-SSA makes Heyon faster

Before `0.99.610a`, C duplicates of standard library modules (`hey_compress.c`, `hey_package_project.inc`, C JSON/path/text/HTTP helpers, and 371 `HeyValue`-by-value wrappers pinned by the retired C AST interpreter `hey_repl.c` / `hey_interp.c`) sat behind an opaque `runtime.o` object boundary:

1. **Opaque C calls blindfolded LLVM:** Calling an external C function inside a loop forced LLVM to assume memory and buffer headers could alias or reallocate, blocking Loop-Invariant Code Motion (`LICM` of `{ data_ptr, len }`), Bounds-Check Elimination (`BCE`), scalar replacement, and SIMD vectorization.
2. **32-byte `HeyValue` marshalling:** Crossing into C shims boxed register scalars into 32-byte tagged cells, adding tag switches and reference-count traffic on every call.

Today (`v0.1.7`), those C duplicates and the C interpreter are physically deleted, the remaining runtime and OS PAL is split into modular C11 units (`runtime/hey_rt_*.c`, `runtime/pal_*.c`, and `runtime/hey_windows_schannel.c`, bundled by `runtime/hey_runtime_bundle.c`), and the compiler driver itself runs in pure Heyon (`heyon build-self`). **Invariant 18** (`test/gate_zero_cruft_architecture.rb`) mechanically enforces this boundary so no C JSON/YAML/Markdown/Base64/URL/Hex parsers or hidden compiler stdlib hijacks can creep back into `runtime/`. Because `stdlib/*.hey` compiles through `MIR-SSA -> LLVM SSA` (with unboxed multi-return `Result` `__mret`, flat AoS record arrays, and direct `@llvm.{cttz,ctlz,ctpop,bswap}.i64` hardware intrinsics), standard library functions specialize and inline directly into caller registers (delivering ~118 MB/s in 100% pure-Heyon `Json.decode`) — while the C OS `PAL` compiles to cached ThinLTO bitcode (`libhey_rt_thinlto.a`, `-flto=thin`) with `memory(...)` and `nocapture` attributes so LLVM sees straight across the boundary.

## What belongs in the C OS PAL (`runtime/`)

The C OS `PAL` owns only low-level target services that touch hardware, threads, or OS kernels:

- Virtual memory, file descriptor, directory, pipe, signal, and child-process syscalls (`open`, `pread`, `pwrite`, `mmap`, `fsync`, `posix_spawn` / `fork`+`exec`, `flock`);
- Nonblocking TCP/UDP sockets, `kqueue` / `epoll` / `poll` / IOCP readiness reactors, and native per-OS TLS (Apple `Network.framework` on macOS, runtime `dlopen` OpenSSL 3 on Linux with zero `-dev` headers, and native Schannel on Windows);
- M:N work-stealing actor scheduler, stackful fibers with idle stack reclaim, zero-copy atomic-RC freeze-on-share & last-use unique moves across mailboxes, bounded inline idle turns, 30 s default Web request budgets, graceful-then-interrupt stop/cancel, lock-free mailboxes, `ulock` / `futex` parking, and `sigaltstack` guard-page recovery;
- Core memory substrates & narrow hardware/buffer primitives: 27-class thread-local slab allocator (`hey_small_alloc_class_0..5`), 16-byte `HeyStr` over 32-byte `SDS` headers, 64-bit `HeyBytesBacking` + SWAR/`memchr` `Bytes.find_byte`, lexical `REGIONS` (`hey_region_push` / `hey_region_pop`), flat `Array` / contiguous AoS `HEY_ARRAY_REPR_RECORD` / shaped-record / inline small-object `HeyJsonObject` / `Map` backing, Clinger/Eisel-Lemire exact float parsing (`hey_float_parse_text`), per-handle lock-free `Streams.fold_lines`, and dense `Tensor.from_bytes_with`/`to_bytes` with lazy CPU-only GPU probe deferral;
- `Native` ABI v2 static and dynamic extension bridge (`hey_native_abi.h` marshalling for external C packages and compiled interactive `heyon` prompt libraries);
- Zero-shell launcher and content-addressed run-cache fast path (`hey_cli_driver.c`, `hey_run_fast.c`), delegating compilation to the pure-Heyon driver (`heyon build-self`).

## What never belongs in C (`stdlib/*.hey` owns all of these)

- Compression, archive, tar, or ZIP codecs (`Deflate`, `Zlib`, `Gzip`, `Xz`, `Zstd`, `Tar`, `Compress`, `Archive`);
- Package manifest parsing, version solving, lockfiles, and registry workflows (`Packages`);
- JSON, JSONL, Base64, Hex, URL, UTF-8, Markdown, path manipulation, `Bytes.hash_slice`, `Tensor.from_json*`, and text formatting (`Json`, `Jsonl`, `Codec`, `Path`, `Text`, `Markdown`, `Bytes`, `Tensor`) — mechanically guarded by Invariant 18 in `test/gate_zero_cruft_architecture.rb`;
- Single-instruction CPU bit intrinsics (`Bits.ctz64`/`clz64`/`popcount64`/`bswap64`), which lower directly to `@llvm.{cttz,ctlz,ctpop,bswap}.i64` in `stdlib/HeyMirLlvm.hey` with 0 lines of C;
- Arbitrary-precision integers (`BigInt`), `.heyx` template lowering (`HeyXFrontend`), HTTP/1.1 RFC 9112 framing, routing, middleware, cookies, `Jobs`, and durable `JobsCluster` orchestration (`Http`, `Web`, `Jobs`, `JobsCluster`);
- Language evaluation, developer tools, or AST interpretation (interactive `heyon`, `heyon fix`, `heyon explain`, `heyon lsp`, and `--dev --tier0` codegen all run in pure Heyon).

## Rules for any new PAL intrinsic

Add a C OS `PAL` function only when an OS syscall, hardware primitive, or scheduler invariant cannot be expressed in `stdlib/*.hey`:

1. Keep the C entrypoint narrow, scalar/slice-oriented, and annotated with truthful purity/borrow metadata in `compiler/schema/`.
2. Declare its internal `extern fn` binding in `stdlib/runtime_bindings/` and write all user-facing policy, validation, and formatting in `stdlib/*.hey`.
3. Verify `stage2 == stage3` fixed-point self-hosting and `gate_cruft_ratchet` (`0` new C cruft).
