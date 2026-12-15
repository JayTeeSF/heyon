Run `ruby test/gate_i64_boxed_call_result.rb /path/to/heyc /tmp/i64-boxed-call`.

A resolved user call whose signature carries a `boxed` result feeds an i64
position -- an i64 parameter of an enclosing call, or the whole integer
expression. The consumer selects the one boxed->i64 representation adapter
(value_to_i64, then release of a carrier its own lines produced) because the
resolved `@t` signature says the representation is boxed, never from the
spelling of the call. The same adapter already serves the boxed local rung and
the `dot_property` runtime-call rung, whose emitted bytes are pinned unchanged.
A `str` result in an i64 position still refuses; withdrawing the `@t` carrier
or naming an identity the plan does not carry refuses.

program.hey is the real hey_durable_log shape: a boxed option read nested as
the argument of a parameter whose kind HIR inferred as i64. It must build with
and print what the interpreter prints.

This is a compiler-helper gate plus one zero-fallback build; not a native
allocation acceptance.
