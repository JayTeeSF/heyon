Run `ruby test/gate_send_pid_identity.rb /tmp/send-pid` (a leading HEYC argument is accepted and ignored; stage 0
is deleted).

`send.jyt` is real Hey source: a simple discarded `send_pid` and a nested one whose arguments are themselves
identity-selected runtime calls (the clock and a property read). The gate compiles it through the product pipeline
(emit-hir, lower-mir, annotate-mir, emit-llvm) and decides from typed facts only (lesson 97):

- the physical MIR, decoded and verified by `tools/hey_ir_query.jyt`: per function exactly one `physical_call` whose
  runtime target is the registry identity `send_pid` (compiler/generated/runtime_callables.json), its ABI symbol
  taken from the record; in the nested function one clock and one property read, in statement order clock,
  property, send (single evaluation in order); a discarded owned result is dropped in the same function;
- the emission facts (`hey-llvm-emission-facts-v2`, digest-bound to the IR): exactly one emitted call per identity;
- the negatives are typed mutants of the physical dump (`hey_ir_query mutate`: withdrawn symbol, wrong runtime
  identity, wrong arity, missing child link), each refused by the encoder, which then writes no IR.

The former hand-written text MIR cases and the `emit.jyt` driver of the retired `HeyLlvm.emit_text` entry are
deleted; the typed entry reads only the serialized module dump. This compiler gate sends no actor messages.
