`JytSyntaxTree.print_source(tree)` emits source from validated structural syntax
and reparses it with the existing canonical lexer/parser. It compares every
semantic slot, child order and explicit grouping. The ignored headers are spans,
unit/node occurrence IDs and occurrence provenance; their exclusion is not a
snapshot authenticity exception. Generated `valid_layout?` checks remain active.
Root kind1 slot2 is consumed `token_count`, as defined by
[the generated constructor](../../../../compiler/generated/final_syntax/JytFinalSyntaxNodes.jyt#L131)
(lines131–132), `final_syntax_nodes.tsv` kind1 and `final_syntax_fields.tsv` field2.
It is derived lexer provenance; all other slots remain in the comparison.

Supported families cover the currently admitted WP23 corpus: ordinary functions
and positional/rest/default parameters, modules/programs, lexical binds/stores,
if/while/until/for, effects, literals, grouping, operator and postfix forms,
arrays/objects/shorthand, named/spread calls and ordinary interpolated strings.
The printer retains literal and interpolation-segment spelling only as admitted
literal payload transport, checked against decoded data through canonical reparse.
The tests additionally use JytLiteralData's decoder for escaped segment data.

Imports, actors/workers, externs, jobs, specs, heredoc interpolation and other
unimplemented families fail closed. Nonrepresentable optional semantic fields
also refuse. It is not a whole-language pretty printer. Existing case/elsif
normalization prints its actual lowered tree. Unless admission remains a
separate current-release repair. This component does not make the MIR-equivalence
or native-cost requirements of WP23 pass.

The release gate explicitly builds a native bootstrap API component, records
its exact source/compiler/component hashes and runs22 assertions. No implicit
interpreter/product fallback or full-product qualification is claimed. Source
mutants returning fixed input source or JSON(AST) each failed9 assertions;
the disqualified lost-root native follow-up is excluded from those proofs.
