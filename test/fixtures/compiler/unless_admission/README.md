This closes the existing WP1/WP23 source-family gap: the canonical lexer did not
reserve unless, and the canonical tree parser treated its line as an expression.
The existing lexer/block owners now represent it as if with ! applied to an
explicit group around the entire authored condition. Original condition children
occur once, then/else bodies stay in order. No HIR/MIR/LLVM semantics were added.
Elsif directly under unless refuses; ordinary if/elsif remains valid.

The syntax oracle compares every semantic node/slot against authored
`if !(left == 1 and right == 2)`, besides explicit kind/order/precedence checks.
The public gate requires the admitted-tree route and existing HIR validation,
then MIR/annotation/LLVM/link/native output. Condition logging proves exactly-once
evaluation, including both Boolean outcomes; outputs cover nested/no-else and
ordinary if/elsif. Seven malformed controls refuse without publishing resolution
or admitted snapshots. boxes_live=0 is a normal cleanup proof, not a direct
exceptional-path leak measurement.

The default gate requires a product pipeline and native resolver. Explicit
component overrides are labelled as such. Source-frozen bootstrap components are
the current focused receipts; full product/Docs qualification is separate.
