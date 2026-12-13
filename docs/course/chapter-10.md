# Chapter 10 — The Runtime and Linking

Chapters 6–9 ended with a `.ll` file. Two components remain between
that file and a running program: the **runtime library** that compiled
code calls for services, and the **link** step that assembles the
final executable. Both are native code — and, as promised in
Chapter 1, both are deliberately semantics-free.

## What a runtime is for

Compiled JAyoTee code is just machine instructions; some things machine
instructions cannot sensibly do alone:

- create and manage **boxed values** (Chapter 4) — allocation, the
  box headers, cloning, releasing memory when values are no longer
  reachable;
- schedule **actors, workers, and jobs** (Chapter 5) — mailboxes, the
  worker pool, work stealing, joining;
- talk to the **operating system** — files, sockets, processes, time.

JAyoTee packages these services as a modular C11 runtime and Platform Abstraction
Layer (`runtime/jyt_runtime_bundle.c` over `runtime/hey_rt_*.c` and `runtime/pal_*.c`,
with public header `runtime/jyt_runtime.h`). The emitted code
from Chapter 9 calls into it through the declared helper surface you
saw in the prelude.

The boundary rule, stated once more because everything depends on it:
the runtime provides *mechanism*, never *meaning*. It can allocate an
object or deliver a message; it does not know what a `for` loop is,
what types exist, or how source code looks. If a service needs
language knowledge, it belongs in JAyoTee, above the MIR boundary.

One rule deserves its own sentence: live operating-system resources
(an open file, a socket) are handed to JAyoTee code as **opaque handles**
— values you can pass around but whose internals only the runtime can
see — never as raw file descriptors or serialized structures a
program could forge or corrupt.

## The runtime's shape, in signatures

From `runtime/jyt_runtime.h` (verbatim; `HeyValue` is the C-side type
of every JAyoTee value, scalar or boxed):

```c
/* lifecycle */
void     hey_runtime_init(void);
void     hey_runtime_shutdown(void);

/* value constructors and management */
HeyValue hey_nil(void);
HeyValue hey_string(const char *value);
HeyValue hey_int(long value);
HeyValue hey_bool(int value);
HeyValue hey_value_clone(HeyValue value);

/* actors (Chapter 5) */
HeyValue hey_actor_spawn(const char *name, HeyActorFn fn, void *arg);
void     hey_actor_send_value(HeyValue actor, HeyValue message);
HeyValue hey_actor_receive(HeyActor *self);
void     hey_actor_join_value(HeyValue actor);
HeyValue hey_supervisor_spawn(const char *name, HeyActorFn fn, void *arg,
                              int max_restarts);

/* worker pools (Chapter 5) */
HeyValue hey_workers_create(const char *name, HeyWorkerFn fn,
                            long count, long capacity);
HeyValue hey_workers_enqueue_builtin(HeyValue pool, HeyValue message);
HeyValue hey_workers_status_builtin(HeyValue pool);
```

Map these onto Chapter 5 and the model clicks into place: `spawn` in
JAyoTee source becomes `hey_actor_spawn`; `send p, msg` becomes
`hey_actor_send_value`; an actor's `receive` loop is
`hey_actor_receive` called by the scheduler. One signature adds a
concept: `hey_supervisor_spawn`'s `max_restarts` implements
**supervision** — a supervisor actor that, when a child actor fails,
restarts it up to a limit instead of letting the whole program die.
This "let it crash, then restart" resilience pattern comes from the
Erlang tradition, and JAyoTee builds it into the runtime rather than
leaving it to each program.

Internally, the pool that runs everything is the Chapter 5 story
realized in C: per-worker ready queues, each worker taking from its
own queue and *stealing batches* from busy peers when idle, and
shutdown paths that drain mailboxes and reclaim dormant actors
without a per-actor stop ceremony.

## Linking: the last step

**Linking** combines compiled pieces into one executable: the object
file produced from your program's `.ll`, the runtime library (when
the Chapter 9 flag says it is needed), and the operating system's
startup code. JAyoTee drives this through a thin native launcher that
invokes the platform's C compiler driver (`clang`) — which knows each
OS's object formats and system libraries — with the exact inputs the
pipeline produced.

```mermaid
flowchart LR
    LL[".ll<br/>(from HeyLlvm)"] --> OBJ["object file<br/>(LLVM assembles)"]
    RT["hey_runtime<br/>(compiled once)"] -.->|if runtime-required| LINK
    OBJ --> LINK["link (via clang)"]
    OS["OS startup code"] --> LINK
    LINK --> EXE["./your-program"]
```

That thin launcher is also the `heyc` command you type: it parses
command-line arguments, invokes the JAyoTee-implemented pipeline stages
in order, and runs this link step — orchestration and mechanics, no
semantics. With it, the tour of the pipeline is complete: every box
from Chapter 2's diagram has now been opened.

## Discussion questions

1. Classify each: garbage collection, operator precedence, mailbox
   delivery order, string escape rules, file opening. Which side of
   the mechanism/meaning line does each fall on, and therefore where
   does it live in JAyoTee?
2. `hey_value_clone` exists because values are immutable but memory
   must still be managed. When does the runtime *actually* need to
   copy, and when can it share? (Research: reference counting.)
3. Supervision restarts a failed actor with fresh state. Give one
   failure it handles beautifully and one it cannot help with.
