Run without rebuilding the compiler:

    HEY_ROOT="$PWD" HEY_STDLIB_PATH="$PWD/stdlib" /path/to/heyc tools/jyt_resolve_program.jyt test/fixtures/compiler/distributed_actor_call.hey /tmp/actor.resolution
    ruby test/gate_distributed_module_closure.rb /path/to/heyc /tmp/actor.resolution /tmp/closure-gate

The resolver already owns Node call identities and links. The regression was
later: undeclared stdlib module ABI defaults to runtime-facade, so the parser
omitted the Hey-only distributed definitions and HIR likewise delegated them.
The gate checks actual actor call/link facts, parsed definitions, and
preserved native Io/Result facade ownership. It also verifies all
projections derived from the per-module ABI declarations. It does not claim
native execution or archive freshness when no archive exists.

DistNode calls Remote.envelope_reply/envelope_error and DistTransport framing and
receive operations. DistRemote also calls DistTransport. These three modules
implement their behavior in Hey and have no native facade; their own declarations
are the authority. Remaining imported modules keep their existing ownership.
