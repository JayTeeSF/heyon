# Performance challenge goals

Jayotee keeps separate evidence for language/code-generation overhead, multicore actor scheduling, resident actor capacity, evented I/O, and application-shaped workloads. Every result must name the exact source, compiler version, target, machine, warmup/repetition policy, and peak RSS where available.

## 1BRC

The programs (examples/one_brc_single.jyt, examples/one_brc_actors.jyt) are ordinary, self-contained Jayotee: read the lines, split, parse_fixed, a map of per-station records, sort and join. No benchmark library, no challenge-specific stdlib, compiler or runtime logic, and no tuning knobs. Correctness is gated against the standalone C reference; speed is measured and published in the release scorecard as it is, and improved only by compiler and runtime work that every program benefits from.

Timings measured before 2026-10-21 came from a benchmark-shaped library and are withdrawn.

## Actor density

`benchmarks/hey/actor_capacity.jyt` measures simultaneously resident actors under a hard memory budget. The current Linux result created one million dormant compiled actors in 672 ms, observed about 384 bytes of RSS growth per actor, and exited in about 0.89 seconds after bulk shutdown.

A billion actors at that density would require roughly 384 GB before mailbox payloads and application state. The goal is therefore honest capacity scaling under an explicit memory limit, not a fixed billion-process marketing claim.

## Actor multicore throughput

`benchmarks/hey/actor_fanout.jyt` keeps many actors runnable and distributes CPU work across collectors. It is the primary scheduler-throughput test. The classic process ring remains useful for message-handoff latency but normally has only one runnable actor and is not proof of multicore scaling.

Current blocker: one globally locked ready queue makes 56 workers slower than four on the present fan-out workload. The next scheduler milestone is per-worker queues plus work stealing while preserving mailbox order, joins, supervision, and cancellation.

## Evented I/O

C10K-style proof must use real nonblocking sockets/readiness, complete every client without timeout, report descriptor limits and memory, and keep cancellation/close races under sanitizer stress. Actor-only simulations are not network evidence.

## Cross-language comparisons

Compare Erlang, C, C++, Java, Python, JavaScript, Ruby, Go, and Rust only with the same workload shape on the same machine. Report wall time, user/system time, peak RSS, throughput, completion count, and failure reason. External results are methodology references, not interchangeable baselines.
