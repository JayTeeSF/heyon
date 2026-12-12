Run `ruby test/gate_notify_children.rb /tmp/notify-children` (a leading HEYC argument is accepted and ignored;
stage 0 is deleted).

`notify.jyt` is real Hey source. `notify_node_down` is an ordinary compiled bool-returning function, not a runtime
facade; `fire_loop` calls it with a record read from a loop element (loop-owned lifetime) and `fire_local` with the
same record read from an ordinary boxed local. The gate compiles it through the product pipeline (emit-hir,
lower-mir, annotate-mir, emit-llvm) and decides from typed facts only (lesson 97):

- the physical MIR, decoded and verified by `tools/hey_ir_query.jyt`: per caller, exactly one `call` whose target is
  the `notify_node_down` definition, exactly three `physical_call` property reads through the runtime property ABI
  (`__property_read`, hey_llvm_counted_property_value) and no value_to_i64 / int_value coercion of the boxed record;
- the emission facts (`hey-llvm-emission-facts-v2`, digest-bound to the IR): the same counts per define;
- the negatives are typed mutants of the physical dump (`hey_ir_query mutate`: wrong runtime identity on a property
  read, missing link, wrong arity), each refused by the encoder, which then writes no IR.

The former hand-written text MIR cases and the `emit.jyt` driver of the retired `HeyLlvm.emit_text` entry are
deleted; the typed entry reads only the serialized module dump. The IR text is never read.
