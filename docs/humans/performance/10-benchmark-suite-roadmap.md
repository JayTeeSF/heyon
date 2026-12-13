# Benchmark suite roadmap

JAyoTee should not claim to be fast from one hand-picked benchmark. The maintained
benchmark suite should grow in layers, each with smoke-scale local runs before
full-scale comparisons.

## Suite families

1. **Language microbenchmarks**: Computer Language Benchmarks Game style ports
   such as binary-trees, fannkuch-redux, fasta, mandelbrot, n-body,
   spectral-norm, regex-redux, reverse-complement, and k-nucleotide. These help
   isolate allocation, recursion, numeric loops, strings, and parsing.
2. **VM/compiler implementation workloads**: Are We Fast Yet style benchmarks
   for dispatch, object/data-model behavior, collections, call overhead, and
   dynamic-language implementation pressure.
3. **Web/framework benchmarks**: TechEmpower-style plaintext, JSON, routing,
   database-query, update, and fortune-rendering shapes once JAyoTee has enough
   HTTP/database framework surface.
4. **File/string parsing macrobenchmarks**: 1BRC, log parsing, CSV/JSONL
   ingestion, UTF-8 validation, codec transforms, and streaming reducers.
5. **Actor/concurrency benchmarks**: ring, ping-pong, fan-out/fan-in, supervised
   worker pools, queue throughput, mailbox pressure, C10K, and scheduler-stress
   workloads.
6. **JAyoTee application macrobenchmarks**: compiler self-hosting passes, parser
   manifests, docs tooling, markdown/link checks, package/build graph work, and
   long-running REPL/server loops.
7. **System/compiler benchmark references**: SPEC-style CPU suites are useful
   methodological references for CPU/compiler measurements, but they should not
   be copied casually; use them to shape run rules, repeatability, and reporting.

## Rules before public comparisons

- Keep exact source, flags, compiler version/pipeline, machine, OS, target toolchain, and run
  command with every result.
- Separate build time, process wall time, and runtime measured inside the app.
- Use confidence tiers and repeatable row/problem sizes.
- Never compare against Erlang, C, C++, Java, Python, JavaScript, Ruby, Go,
  Rust, or any other language without matching benchmark methodology and source.
- Prefer reporting ranges and tradeoffs over a single headline number.

## Near-term slices

- Replace the global actor-ready queue with per-worker queues and work stealing, then rerun capacity and fan-out with the same source and memory ceilings.
- Run the target-Mac one-billion-row 1BRC C/Python/JAyoTee suite with precompiled binaries and phase timings.
- Add same-machine tiny-launch baselines so process/runtime/harness floors remain separate from language operation cost.
- Keep actor capacity, actor fan-out, ring latency, and real evented-I/O stress as distinct benchmark families.
- Add a shared TSV schema and machine metadata to every maintained benchmark family before publishing cross-language claims.
