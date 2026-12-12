# Actor-owned network-IO — v1 (RULED conservative move-only model)

Implements the maintainer ruling from `docs/agents/p2-actor-owned-io-fork.md`:
"make the failure obvious before making it clever." Runtime-only change (no P2 core
files, no self-host rebuild). Run any fixture with the interpreter:

    HEY_STDLIB_PATH=stdlib ./bin/jayotee examples/actor-owned-io/<file>.jyt

## Semantics (fixed by the ruling)
- A raw governed io-handle (io_kind SOCKET / LISTENER / TLS) is NOT actor-sendable by
  ordinary cloning. An ordinary send/spawn of one is REJECTED with an explicit error
  (was: a silent refcount-share of the fd/SSL* across two threads).
- Explicit ownership transfer only, via `Io.into_actor(handle)`: the next send/spawn that
  carries the armed handle MOVEs the OS resource into a fresh struct the receiver solely
  owns, and POISONS the sender's reference (any later `Io.*` on it is a clean runtime
  error, never UB).
- TOP-LEVEL handle only. A handle nested inside a record/array is NOT auto-moved (it falls
  through to the historical copy/share; documented v1 boundary — not miscompiled).
- Alias / multiple-owner (refs>1) FAILS CLOSED: a hard error, no dup, no shared fallback.
- Immutable values / RemotePid / ordinary boxed data copy/share unchanged. Cancel tokens,
  files, pipes, UDP, mappings, processes are NOT governed (they cross as before).

## Ownership is expressed STRUCTURALLY (not via a refcount threshold)
`Io.into_actor(handle)` is NOT an ordinary stdlib function. The interpreter intercepts the
call and BORROWS the source binding (no clone), so sole-ownership is the true `refs==1` at
the borrow instant — a genuine second live binding (alias) reads as `refs>1` and is a hard
error. This is immune to how many incidental temporaries any call wrapper introduces
(there is no wrapper). On success the handle is ARMED in place; the single OS-resource atom
(fd + SSL* + timeout + mapping) is MOVED into a fresh sole-owned struct for the receiver
only at the COMMITTED mailbox insertion (`hey_io_handle_commit_transfer`), and the source is
poisoned then. A FAILED enqueue (dead actor) never reaches the take, so the sender keeps a
valid, usable socket.

## API spelling chosen (FOR MAINTAINER CONFIRMATION)
`Io.into_actor(handle)`. The SEMANTIC ruling is fixed; only this surface name is open.
Idiom: transfer inline — `send worker, Io.into_actor(sock)` /
`spawn Worker(Io.into_actor(sock))`. Binding the armed handle to a second name while the
original stays live is a genuine alias and fails closed; use the inline form.

## Gates
- gate1_accidental.jyt        — ordinary send of a raw socket -> explicit error (no hang)
- gate1b_spawn_accidental.jyt — ordinary spawn arg raw socket -> explicit error (no hang)
- gate2_transfer.jyt          — Io.into_actor move via send; worker uses it; source poisoned
- gate2b_spawn_transfer.jyt   — Io.into_actor move via spawn; worker uses it; source poisoned
- gate3_alias.jyt             — move with a second reference -> hard error, fail-closed
- gate4_nonreg.jyt            — string / int / nested object still cross unchanged
- gate5_nested.jyt            — handle nested in a record is NOT auto-moved (top-level only)

## Structural-ownership verification (maintainer follow-up)
`allocations()` exposes narrow governed-io counters (`io_transfer_arms`, `io_transfer_takes`,
`io_transfer_poisons`, `io_handle_closes`, `io_governed_clones`). The proof fixtures assert:
- proof_a_one_obligation.jyt    — exactly one atom moved, none left in sender (takes=1, poisons=1, closes=1)
- proof_b_no_reclone.jyt        — the transit path re-clones nothing (gclones=1 = only the carrier; takes=1)
- proof_c_failed_enqueue.jyt    — a failed transfer leaves the sender valid+usable (takes=0, poisons=0)
- proof_d_poison_once.jyt       — a success poisons exactly once (poisons=1, not 0, not 2)
- proof_e_close_once.jyt        — receiver release closes the fd once (closes=1); run under HEY_RC_ASSERT=1
- proof_f_semantic_alias.jyt    — incidental temporaries never cause a false alias rejection
- proof_f2_alias_rejected_despite_temporaries.jyt — a genuine 2nd binding is rejected regardless of temporaries
- proof_g_perturbation.jyt      — 0 vs N incidental clones -> identical semantics (perturbation-invariant)

Run e.g. `HEY_STDLIB_PATH=stdlib ./bin/jayotee examples/actor-owned-io/proof_a_one_obligation.jyt`.

## Implementation locus
- `runtime/hey_repl.c`: interpreter intercepts `Io.into_actor(<arg>)` in `eval_expr_with_env`
  and borrows the binding via `repl_borrow_binding` (no clone) -> `hey_io_into_actor_arm_borrowed`
  / `hey_io_into_actor_arm_owned`.
- `runtime/hey_runtime.c`: struct `HeyIoHandle` gains `transfer_armed` + `poisoned`;
  `hey_io_handle_commit_transfer` is the structural atom take + source poison;
  `hey_io_handle_cross_actor_boundary` rejects unarmed/moved handles and commits armed ones,
  routed from `hey_value_isolate_owned`. `hey_actor_enqueue_take` rejects an accidental raw
  handle up front and defers the take to committed insertion (so a failed enqueue leaves the
  sender valid). Poison is enforced in `hey_io_stream_handle` / `hey_io_kind_handle`.
- `stdlib/Io.jyt`: doc note only (Io.into_actor is interpreter-intercepted, not a stdlib fn).

## Follow-ups (out of scope for v1)
- Recursive/transitive containment: move a handle embedded in a record/dispatch table
  (needs an isolate_owned deep-scan + per-subgraph aliasing check).
- Static borrow-analysis (reuse the COMPILER_NODE_BORROW path) so use-after-move is a
  compile-time error, not only a runtime poison.
- Product compiler (bin/jayotee build, LLVM) support for `io_into_actor` so compiled programs can transfer too
  (this slice is interpreter/runtime-only per the ruling).
