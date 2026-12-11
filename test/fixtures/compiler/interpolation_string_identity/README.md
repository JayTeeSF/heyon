# Semantic String interpolation identity controls

These source programs run through the canonical admitted HIR, ordered MIR,
independent physical verification and LLVM pipeline. The gate invokes existing
`validate-hir`/`validate-mir` commands. It reads typed runtime call targets only
after validation, selecting the implicit formatter ID from the existing authored
role and runtime registry. It does not parse source or generated compiler code to
classify a call. Known String segments have zero formatters; Int, Bool, List and
dynamic Value retain the formatter. Explicit custom/user functions retain their
original calls and visible effects.

`compound` checks the actual ordered dependency graph: a+b, then L+that result,
then that result+R, and say of the final binding. Both ordinary String add and
its explicit consuming string_append lowering carry those operands. No test
expression is reparsed or reconstructed. Compound effects and nested
interpolation also require exact native output and evaluation order.

Successful native fixtures require exact output and balanced boxes with live0.
Aliases stay usable and effects occur once in source order. Counted-NUL cases
check length/equality without transporting counted data through a C string.
`raw_boundary` remains a required actual Text.lower raw ABI failure with exit70
and its exact first diagnostic; an earlier unsupported lowering is a failing
case, not a substituted pass. Fatal process exit is not managed recovery proof.

Default execution requires every fixture. `CASES` permits explicit scoped
investigation and lists required unrun cases in its receipt. A pinned diagnostic
pipeline is separate from product qualification. Runtime objects come from
current bundles or an exact same-tree dependency/compiler/profile/object receipt.
The obsolete textual identity probe and the gate's old stage-probe planning
calls are removed. The separate stage-equivalence caller is still migration debt.
