Run `ruby test/gate_clock_concat_identity.rb /tmp/clock-concat` (a leading HEYC argument is accepted and ignored;
stage 0 is deleted).

`clock.jyt` is real Hey source: a branch-bearing, a linear and a nested str return, each ending in the native
clock `Time.now_ns()`. The gate compiles it through the product pipeline (emit-hir, lower-mir, annotate-mir,
emit-llvm) and decides from typed facts only (lesson 97):

- the physical MIR, decoded and verified by `tools/hey_ir_query.jyt`, carries exactly one `physical_call` with
  `abi.symbol` hey_llvm_now_ns_i64 per clock function;
- the emission facts (`hey-llvm-emission-facts-v2`, digest-bound to the IR) count exactly one hey_llvm_now_ns_i64
  call in each clock define and no call into a Hey-defined or archive wrapper (no display-name or wrapper clock call);
- the negatives are typed mutants of the physical dump (`hey_ir_query mutate`: withdrawn symbol, wrong runtime
  identity, wrong arity, missing link), each refused by the encoder, which then writes no IR.

The former hand-written text MIR (`return.mir`) and the `emit.jyt` driver of the retired `HeyLlvm.emit_text` entry
are deleted; the typed entry reads only the serialized module dump. The IR text is never read.
