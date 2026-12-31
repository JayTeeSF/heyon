# Distributed Heyon: work, durability, and package boundaries

> **Status update (`v0.99.617a`):** `stdlib:JobsCluster` and `stdlib:Distributed` now ship durable write-ahead logging (`wal_path`), a fail-closed `quorum_log` (`{append, replay}`) replication hook, per-key `partition_by` shard ordering, and automatic `SIGTERM` graceful draining backed by `Process.install_sigterm_handler()` (verified by `test/gate_v617a_distributed_quorum_drain.sh`). See [Jobs](../developers/stdlib/jobs.md) and [Concurrency and Jobs](../developers/concurrency-and-jobs.md) for current usage. The sections below preserve the original 2026-09-05 architecture recommendation and package-boundary rationale.

Design recommendation, 2026-09-05. This document adds a contract and implementation
sequence; it does **not** announce a distributed Jobs implementation. The article
[How to run Distributed Heyon](https://www.heyon.dev/articles/heyon-distributed-walkthrough.html)
is the motivating design: ordinary immutable jobs, more workers, and visible
failure handling. Its `Jobs.cluster`/`Jobs.map` example remains proposed syntax.

## Decision

Keep portable distribution in Heyon's standard library. Keep storage engines and
replication policies in independently versioned packages. Offer durable jobs by
composing the two through a narrow provider contract, without introducing a
compiler primitive or a compulsory journal into every distributed program.

`hey_durable_log` should be the first durability provider, not copied into stdlib.
It already implements the difficult storage boundary, has its own native build,
format version, recovery and failure gates, and its replication adapter already
uses Distributed Heyon. Making stdlib depend on that package would reverse that
dependency and couple ordinary messaging to storage release and deployment work.
An eventual stdlib facade is possible without moving the storage implementation.

| Owner | Responsibility |
|---|---|
| Compiler/runtime | Immutable value semantics, local actors, safe blocking I/O execution, timer/readiness primitives |
| Stdlib distribution | Codec, remote identity/incarnation, explicit send/call outcomes, node connection ownership, bounded admission, monitoring and portable observation |
| Stdlib Jobs contract | Stable job identity, immutable arguments, handler/build identity, attempt/result states, explicit retry and cancellation policy, provider integration |
| Node service (`clusterd`, working name) | Supervise listeners and connections; own mutable peer state; reconnect with bounds; expose authenticated services |
| Optional packages | Durable log, quorum replication, deployment integration, specialized placement/discovery and storage adapters |
| Application | Side-effect idempotency, authorization, payload retention, retry policy and business completion criteria |

The node service can initially ship as an optional executable/package consuming
stdlib; its reusable protocol and node semantics belong in stdlib. Neither a
daemon process nor gossip nor a particular discovery service is mandatory.
Configured seeds and explicit worker capabilities are sufficient for the first
product. Membership reports reachability, not authority to acknowledge writes.

## What “the work will run” can mean

A reachable worker is not a durable queue. Durable acceptance is not completion.
No system can promise eventual completion with permanent loss of every durable
copy, no compatible workers, infinite handler failures, or permanent partitions.
The useful promise is conditional: accepted work remains recoverable and eligible
for attempts until an explicit durable terminal outcome, while the declared
storage fault budget and availability assumptions hold.

| Mode | Acceptance boundary | After loss | Appropriate work |
|---|---|---|---|
| Ephemeral messaging | Transport accepted bytes | May lose unprocessed work; caller observes uncertainty | Live telemetry, replaceable presence, interactive requests |
| Recoverable local jobs (proposed) | Submission persisted through local durability barrier | Coordinator restart replays work; host/disk loss is outside guarantee | Thumbnail generation, local indexing, batch imports |
| Quorum-backed jobs (proposed) | Submission committed according to provider's quorum contract | Can recover within the provider's tested replica/failure budget | Paid export jobs, business workflows, ingestion that must survive host loss |
| Effectively-once business effect | Durable job protocol plus transactional/idempotent effect sink | Repeated attempts converge on one application effect | Billing API with durable idempotency key, transactional materialization |

The final row is an application protocol, not an `exactly_once: true` scheduler
option. At-least-once **attempts** are the practical durable default; execution
can overlap after a suspected worker loss. A handler may run twice even when one
result is accepted. A completed job need not imply a separately stored result
blob is durable: the blob must reach the requested durability before its pointer
is acknowledged as a durable result.

## Current evidence and limits

Source inspected: Heyon `a3fcde527`; `hey_durable_log`
`f934d2da13d66d9d51cabd7d6490df254546e808`; article checkout `649101c9`.
The article was read from `docs/humans/distributed-heyon-work-and-durability.md`
in that local checkout. This is source inspection, not a new execution of the
package's cluster gates or a verification of the deployed article.

- [`DistRemote.hey`](../../stdlib/DistRemote.hey) specifies no implicit send
  retries. Send success means accepted for transport, not remote processing.
  Calls correlate one reply; a timeout can follow successful remote processing.
  Its synchronous loop currently discards unrelated frames and therefore cannot
  be shared by concurrent callers or advertised as a connection multiplexer.
- [`DistNode.hey`](../../stdlib/DistNode.hey) carries incarnation identity and
  rejects stale addressed incarnations. Peer loss is suspicion; it cannot
  distinguish partition from death. Local actor-name routing is not a global
  registry or durable identity for a job.
- [`Jobs.hey`](../../stdlib/Jobs.hey) wraps runtime-owned local Jobs. There is no
  implemented `Jobs.cluster` in that module. Local Jobs features alone do not
  establish remote placement or durable distributed recovery.
- The package's `main.hey`/README define local durable append and replay.
  `cluster.hey` returns `quorum_durable` only after the declared majority confirms;
  a quorum error may still leave a local durable append. It is **not** evidence
  that no record exists. `cluster_remote.hey` currently opens a connection per
  record. The README reports real three-process replication, leader fencing,
  divergent-tail repair, and live REJECT partition tests; these supersede the
  older roadmap note that live partition acceptance was still open.
- The same README explicitly leaves silently dropped-packet connect deadlines
  open. Reply timeout does not bound connect. Blocking journal I/O must also run
  in an execution context allowed to block; the new local `Actor.call` bridge
  does not make native journal operations safe on pooled actor workers.

The contract should promise no global ordering between senders, connections or
reconnects. Ordered bytes on one connection do not imply ordered completion of
handlers. Jobs that require a business order need an explicit partition key and
sequenced reducer. Remote monitor loss must not automatically cancel or retry a
job; the job policy interprets that observation and records the resulting action.

## Durable job protocol to implement

Keep protocol records ordinary immutable values. Deploy handlers on workers;
do not serialize closures or automatically ship code. The following record names
are a proposed wire/storage schema, not available Heyon API spellings.

1. A client supplies `job_id` scoped to application/tenant, a handler name and
   version, immutable arguments, and an explicit policy. Persist `submitted`
   before returning a durable acceptance receipt. Bind the ID to a canonical
   request digest; same ID plus different work is a conflict, not a retry.
2. A single authoritative reducer per partition checks IDs and state. The
   provider must serialize/fence competing coordinators; a process-local map
   and a replicated append alone do not supply conditional state transitions.
   Persist `assigned(job_id, attempt_id, authority_epoch, worker_incarnation)`
   before dispatch. A crash between assignment and dispatch is recoverable.
3. A worker verifies handler/build compatibility and admission capacity, then
   executes. Every reply names the job, attempt, and authority epoch. A durable
   submission ID persists across node incarnations; a transport reference does
   not. Never reuse a timed-out attempt ID for a new attempt.
4. Persist the accepted result/terminal transition before reporting durable
   completion. Accept completion only for an authorized attempt under the
   recovery policy; duplicate or stale completion cannot overwrite a terminal
   result. Record late replies for observation.
5. Recovery replays committed records into the same reducer. A lost worker or
   uncertain reply makes a job eligible for policy-controlled reassignment,
   not proof that the previous attempt stopped. Persist new attempt authority
   before dispatch. A newer epoch fences scheduler state; an external effect
   sink must also honor fencing/idempotency to fence the actual effect.
6. Cancellation is a request until a durable terminal transition is committed.
   It cannot undo an already executed effect. Resolve completion/cancellation
   races through the authoritative ordered reducer and expose the winner.

Keep refused, accepted, unknown, and completed distinct. A pre-admission refusal
means no acceptance occurred. A timeout, lost receipt, or ambiguous provider
failure returns an unknown outcome with the same client job ID for lookup/retry.
Deduplication lookup must consult authoritative recovered state, not an arbitrary
replica or an eventually consistent membership cache.

Finite retries lead to a durable failed/dead-letter outcome, not an eternal
promise to succeed. Bound queued jobs, in-flight attempts, payload bytes, result
bytes and retry rate independently. Persist terminal outcomes through a stated
retention period. After dedupe history expires, either reject expired IDs or
explicitly end the duplicate-effect guarantee; do not silently accept an old ID
as fresh work while claiming permanent deduplication.

### Narrow durability provider boundary

Use a provider-owned append/replay/authority adapter. It must declare receipt
durability, record ordering scope, unknown-outcome behavior, recovery visibility,
fencing and retention constraints. Stdlib consumes those facts; it must not
reimplement election, quorum arithmetic or storage repair. Provider failure must
never silently downgrade a quorum request to local or volatile acceptance.

`hey_durable_log` supplies storage and replication pieces, but its raw append
API is not yet the entire job-state contract. A job adapter must prove which
records are authoritative after a failed quorum append and a leadership change.
Dispatching every locally replayable record would incorrectly elevate a local
tail to quorum-accepted work. Define/recover the authoritative committed frontier
with the provider before dispatch; do not infer it from a receipt a crashed
coordinator might have lost.

## Concrete use cases

**Image/video processing:** submit source-content hash, transform version and
output key. Workers write to content-addressed output and publish one durable
result pointer. Retrying is cheap to reason about because the output is
idempotent. Start with a local journal and two remote workers; add quorum only
when surviving coordinator-host loss is required.

**Journal mutation/materialization:** the existing journal owns accepted
mutations. A downstream job cursor consumes committed positions and checkpoints
materialization progress durably. Replaying an event applies an idempotent
mutation keyed by its journal identity. Do not acknowledge the same business
write independently in two unrelated logs without a transactional outbox or a
defined recovery protocol.

**Recall Coach media/export preparation:** queue generation of TV bundles or
exports, retain job status across server restarts, and let TV/web clients query
the receipt. Keep live display/presence traffic ephemeral. An unavailable Apple
TV is a destination status, not a reason to repeat already completed generation.

**External billing/email/webhooks:** require the destination's durable idempotency
key or an application reconciliation path. A worker can crash after the remote
effect but before saving its result; a durable queue alone cannot close that gap.

## Conformance matrix and first implementation slice

| Fault / race | Required observation | Discriminating negative control |
|---|---|---|
| Crash before durable acceptance | No accepted receipt; retry same ID is safe | Acknowledge before append barrier; accepted job disappears after crash |
| Lost submission receipt after barrier | Lookup/retry resolves same job | Disable ID binding; retry produces two jobs |
| Crash after assignment before send | Replay schedules eligible work | Remove replay recovery; accepted work remains stranded |
| Worker completes, reply is lost | Retry policy exposes possible duplicate attempt | Treat timeout as not executed; effect count demonstrates duplicate |
| Old worker completes after reassignment | Stale attempt cannot overwrite terminal state | Remove attempt/epoch check; stale result wins |
| Coordinator minority during live partition | No quorum acceptance or unfenced authoritative transition | Count local append as quorum; minority returns accepted |
| Packet DROP during connect | Configured total deadline bounds resource use | Remove connect deadline; kernel wait exceeds bound |
| Restart with uncertain/local-only tail | Dispatch only authoritative accepted/recovered work | Replay all local entries; rejected tail executes |
| Retry with same ID, different payload | Explicit conflict | Disable digest binding; different work silently replaces original |
| Cancellation races with completion | One ordered durable terminal outcome | Independent state writers publish contradictory terminal results |
| Queue full / retry storm | Bounded admission and observable refusal | Bypass cap; queue/in-flight count exceeds declared limit |
| Dedupe record expires | Explicit expiry behavior | Forget record silently; old ID executes again under claimed guarantee |

The next code slice should be **one durable job partition, two workers, one
idempotent handler**, with a provider adapter and no automatic discovery. First
pin the replay/authority boundary above with `hey_durable_log`. Then implement
the ordinary-Heyon reducer and drive its actual append/dispatch/replay consumer
through crash injection. Keep transport peer ownership outside the reducer.
Do not launch a separate distributed Jobs framework that bypasses ordinary Jobs.

Run that consumer compiled with fallback disabled; prove the negative controls
fail before accepting it. Add worker loss, lost receipt and coordinator restart
before adding quorum failover, multi-partition placement or sophisticated
discovery. Reuse the package's real-peer/partition gates; add job-level evidence
on top rather than treating log replication tests as proof of job execution.

Expose accepted/queued/running/completed/failed/cancel-requested/unknown counts,
oldest queued age, attempt/retry counts, stale replies, durability level and
provider health from the first slice. Node incarnation and per-source sequence
order observations; unsynchronized wall clocks cannot establish cross-node order.
