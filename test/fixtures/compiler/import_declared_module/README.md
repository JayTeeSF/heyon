This gate checks the production ProgramResolution implementation using an existing
interpreter binary, without rebuilding the compiler:

    ruby test/gate_import_declared_module.rb /absolute/path/to/heyc /absolute/output/dir

The import loader supplies canonical source-unit/import-path/target-unit edges.
JytNames joins each scoped import occurrence to its provider's declared module
interface. Qualified calls use the same lexical visibility and winning-binding
score as ordinary names, and look up signatures only in that winning provider.
An otherwise-unbound qualified reference whose exact module/member signature is
present elsewhere in the transitive graph is rejected as a missing direct import;
the separate `gate_direct_module_visibility.sh` covers that refusal and its
same-name receiver controls.
Import namespace bindings are hoisted under the existing syntax role policy:
`scopes` deliberately resolves both before and after its function-local import.
`order` checks the existing latest hoisted binding rule. Other controls cover
local module and value shadowing, two providers declaring the same module, normalized path
aliases, and refusing the filename as an undeclared namespace.

The carrier fixture separately removes the import fact, gives it the wrong source
unit, or supplies an invalid target. Missing authority produces zero calls; an
out-of-range target refuses. These are resolver tests, not native lowering tests.
