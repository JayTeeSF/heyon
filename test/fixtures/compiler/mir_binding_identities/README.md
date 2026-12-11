The binding gate uses the existing pipeline `validate-hir` and `validate-mir`
commands on records emitted from actual admitted source. It no longer builds a
textual MIR probe, fabricates source-shaped MIR expressions or runs a separate
checked-body planner. `gate_mir_record_bindings.rb` replaces that caller group.

The scope fixture checks original numeric HIR bindings for an inner initializer,
inner body and following outer use. Its native output also checks counted NUL
data, binding-looking literal/field/function labels, callable values, iteration
and an alias retained across indexed collection update. Sparse nonmonotonic MIR
names must remain valid. Typed mutations exercise duplicate declarations,
use-before-definition, branch and loop escapes, undefined cells, dynamic callees,
index receivers and direct call arguments; refused annotation preserves output.

The original ordered, Text.lower, worker and actor programs remain required
source-to-native positives. Default execution runs every case and fails for any
unsupported or incorrect case. `CASES` selects an explicitly scoped diagnostic
run; its receipt lists required unrun cases and cannot qualify the full gate.

The old textual HIR H2 ordering and MIR projection-visit counters are retired
with that representation. Current HIR declaration validation and MIR executable
binding checks remain authoritative. No linear-time or full-release claim is
made by this component; stage cost needs separate measured qualification.
