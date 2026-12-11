Run `ruby test/gate_has_condition_identity.rb /path/to/heyc /tmp/has-condition` (HEYC is ignored;
the product driver build/hey-selfc compiles; HEY_SELFC overrides it).

The resolved condition carries runtime target 533067604 and semantic operation 6.
Its existing native runtime shim owns dynamic collection/key dispatch and
returns an i64 boolean. Declaring bool(boxed,boxed) in the ABI schema lets the
existing typed call evaluator preserve the property child and lets the condition
consumer convert the result to an LLVM branch predicate. No new emitter logic
or spelling-based operation selection is introduced.

condition.hey carries the property child, the explicitly indexed child and the
literal key as Hey source, compiled through the product pipeline
(hey-selfc --emit-complete-mir, then emit-llvm-mir --facts). The gate reads the
one native has shim call per definition from the emission facts
(functions[].calls), the branch predicate from the facts truth_test decision
(form icmp-ne-false), the runtime target and operation identity from the MIR
records, and derives the negatives (withdrawn runtime authority, mismatched
runtime identity, wrong arity, mismatched operation) as typed record mutants
through tools/hey_ir_query.hey mutate; each must be refused. No generated text
is read. Native actor execution remains an integration check after compiler
regeneration.
