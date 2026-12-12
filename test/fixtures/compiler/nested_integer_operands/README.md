# Nested integer operand regression

Run `sh test/gate_nested_integer_operands.sh` from the checkout. It interprets
HeyLlvm with the checkout's hermetic runner and existing `build/jayotee`, assembles
small emitted LLVM objects with clang, and links the supplied runtime objects.
It does not build a compiler seed or invoke a fallback emitter.

The first expression is the exact `centered` initializer carried in the supplied
NeuralNetwork linked MIR. The first loss is in `hey_llvm_int_expr_value`: after
splitting a binary expression, the old right-child dispatch treats a leading
parenthesis as a leaf (`find(rhs_operand, '(') > 0` excludes offset zero).
The repair routes both children through the existing expression evaluator.

Minispec asserts acceptance and unknown-child-target rejection. A native C oracle
checks all seven emitted expressions for 130 row/column pairs each, including
negative operands, precedence, associativity, and mixed user/runtime calls.
Calls intentionally print `decoy` but carry `@t0.1`, the helper's identity; the
real decoy at `@t0.2` returns 999. Native results therefore check target identity,
not merely successful emission or the presence of a symbol in LLVM text.

The header is a minimal linked MIR library with an unfinished subject body, which
the Minispec supplies for each expression. MIR is the owning observable boundary
for this emitter defect; no parser, resolver, HIR, or runtime source is changed.
The whole archive build, the BloomFilter property argument refusal, and the
DynamicProgramming boxed-subscript arithmetic refusal remain outside this repair.
