# The runtime boundary: pure-Jayotee stdlib over a thin C OS PAL

A self-hosted compiler means parsing, name resolution, type inference (`HeyHirInference`), Static Single Assignment (`MIR-SSA`) optimization, lifetime planning (`HeyMirOwnership`), verification (`HeyMirVerify`), and LLVM emission (`HeyMirLlvm`) are all written in Jayotee. Compiled Jayotee binaries still link a thin C **Operating System Platform Abstraction Layer (`PAL`)** for kernel syscalls, M:N actor scheduling, and raw slab memory—and nothing above that line.

```text
User .jyt + pure-Jayotee stdlib/*.jyt
        |
        v
Jayotee 8-stage compiler (MIR-SSA -> HeyMirVerify -> HeyMirLlvm)
        |
        v
LLVM SSA (.ll: i64, double, 16B HeyStr, 63b InlineInt, !range, !tbaa)
        |  cross-language inlining (-flto=thin)
        v
Cached ThinLTO OS PAL bitcode (pal.bc) -> native executable
```

## Why moving standard library code from C into MIR-SSA makes Jayotee faster

Before `0.99.610a`, C duplicates of standard library modules (`hey_compress.c`, `hey_package_project.inc`, C JSON/path/text/HTTP helpers, and 371 `HeyValue`-by-value wrappers pinned by the retired C AST interpreter `hey_repl.c` / `hey_interp.c`) sat behind an opaque `runtime.o` object boundary:

1. **Opaque C calls blindfolded LLVM:** Calling an external C function inside a loop forced LLVM to assume memory and buffer headers could alias or reallocate, blocking Loop-Invariant Code Motion (`LICM` of `{ data_ptr, len }`), Bounds-Check Elimination (`BCE`), scalar replacement, and SIMD vectorization.
2. **32-byte `HeyValue` marshalling:** Crossing into C shims boxed register scalars into 32-byte tagged cells, adding tag switches and reference-count traffic on every call.

In `v0.99.617a`, those C duplicates, the C interpreter, and `runtime/hey_runtime_core_adapters.{h,inc}` are physically deleted, the remaining runtime and OS PAL is split into modular C11 units (`runtime/hey_rt_*.c`, `runtime/pal_*.c`, and `runtime/hey_windows_schannel.c`, bundled by `runtime/hey_runtime_bundle.c`), and the compiler driver itself runs in pure Jayotee (`jayotee build-self`). Because `stdlib/*.jyt` compiles through `MIR-SSA -> LLVM SSA`, standard library functions specialize and inline directly into caller registers — while the C OS `PAL` compiles to cached ThinLTO bitcode (`pal.bc`, `-flto=thin`) with `memory(...)` and `nocapture` attributes so LLVM sees straight across the boundary.

## What belongs in the C OS PAL (`runtime/`)

The C OS `PAL` owns only low-level target services that touch hardware, threads, or OS kernels:

- Virtual memory, file descriptor, directory, pipe, signal, and child-process syscalls (`open`, `pread`, `pwrite`, `mmap`, `fsync`, `posix_spawn` / `fork`+`exec`, `flock`);
- Nonblocking TCP/UDP sockets, `kqueue` / `epoll` / `poll` / IOCP readiness reactors, and native per-OS TLS (Apple `Network.framework` on macOS, runtime `dlopen` OpenSSL 3 on Linux with zero `-dev` headers, and native Schannel on Windows);
- M:N work-stealing actor scheduler, stackful fibers with idle stack reclaim, zero-copy atomic-RC freeze-on-share & last-use unique moves across mailboxes, bounded inline idle turns, 30 s default Web request budgets, graceful-then-interrupt stop/cancel, lock-free mailboxes, `ulock` / `futex` parking, and `sigaltstack` guard-page recovery;
- Core memory substrates: 27-class thread-local slab allocator (`hey_small_alloc_class_0..5`), 16-byte `HeyStr` over 32-byte `SDS` headers, 64-bit `HeyBytesBacking`, lexical `REGIONS` (`hey_region_push` / `hey_region_pop`), flat `Array` / shaped-record / inline small-object `HeyJsonObject` / `Map` backing;
- `Native` ABI v2 static and dynamic extension bridge (`hey_native_abi.h` marshalling for external C packages and compiled interactive `jayotee` prompt libraries);
- Zero-shell launcher and content-addressed run-cache fast path (`hey_cli_driver.c`, `hey_run_fast.c`), delegating compilation to the pure-Jayotee driver (`jayotee build-self`).

## What never belongs in C (`stdlib/*.jyt` owns all of these)

- Compression, archive, tar, or ZIP codecs (`Deflate`, `Zlib`, `Gzip`, `Xz`, `Zstd`, `Tar`, `Compress`, `Archive`);
- Package manifest parsing, version solving, lockfiles, and registry workflows (`Packages`);
- JSON, JSONL, Base64, Hex, URL, UTF-8, Markdown, path manipulation, and text formatting (`Json`, `Jsonl`, `Codec`, `Path`, `Text`, `Markdown`);
- Arbitrary-precision integers (`BigInt`), `.jytx` template lowering (`HeyXFrontend`), HTTP/1.1 RFC 9112 framing, routing, middleware, cookies, `Jobs`, and durable `JobsCluster` orchestration (`Http`, `Web`, `Jobs`, `JobsCluster`);
- Language evaluation, developer tools, or AST interpretation (interactive `jayotee`, `jayotee fix`, `jayotee explain`, `jayotee lsp`, and `--dev --tier0` codegen all run in pure Jayotee).

## Rules for any new PAL intrinsic

Add a C OS `PAL` function only when an OS syscall, hardware primitive, or scheduler invariant cannot be expressed in `stdlib/*.jyt`:

1. Keep the C entrypoint narrow, scalar/slice-oriented, and annotated with truthful purity/borrow metadata in `compiler/schema/`.
2. Declare its internal `extern fn` binding in `stdlib/runtime_bindings/` and write all user-facing policy, validation, and formatting in `stdlib/*.jyt`.
3. Verify `stage2 == stage3` fixed-point self-hosting and `gate_cruft_ratchet` (`0` new C cruft).
