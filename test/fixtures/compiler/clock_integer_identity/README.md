Run `ruby test/gate_clock_integer_identity.rb /path/to/heyc /tmp/clock-int` (HEYC is ignored; the
product driver build/jyt-selfc compiles; HEY_SELFC overrides it).

A leading call carrier belongs to the first arithmetic operand. The integer
consumer previously offered the entire addition to that call's fixed-arity ABI
and refused before splitting operators. Dispatch now requires a complete call
extent. The existing precedence splitter reattaches the complete @t/@r carrier
to its left operand, preserving runtime authority instead of only @t.

clock.jyt carries the local, linear return, branch return and nested arithmetic
shapes as Hey source; it is compiled through the product pipeline
(hey-selfc --emit-complete-mir, then emit-llvm-mir --facts). The gate reads the
one native clock call per definition and the absence of facade/user-link calls
from the emission facts (functions[].calls), the clock < mul < add order from
the physical MIR records, and derives the negatives (withdrawn identity, wrong
identity, wrong arity, missing link) as typed record mutants through
tools/hey_ir_query.jyt mutate; each must be refused without publishing LLVM.
No generated text is read, and no native compiler rebuild or runtime acceptance
is performed by this gate.
