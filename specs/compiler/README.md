# Compiler implementation specifications

These checks are **not** part of the Hey language conformance suite. They test
this repository's product compiler pipeline and its executable architecture contracts.

Language implementers should start with `specs/conformance/manifest.json`.
They do not need to emit official HIR/MIR, use LLVM, or share the official
compiler architecture. The official implementation is described by `docs/humans/compiler-pipeline.md`; independent Hey implementations only need to satisfy language conformance.

The maintained official pipeline is now two-level:

```text
.jyt source -> semantic hey-hir 0.1 -> ABI hey-mir 0.1 -> direct LLVM
```

HIR/MIR production, validation, and lowering are owned by Hey modules in
`stdlib/JytHir.jyt` and `stdlib/JytMir.jyt`. Native C is private Stage-0 recovery/comparison machinery. It must not become a competing public compiler path.

`926_llvm_boxed_return_mixed_parameter_abi.jyt`
protects the mixed parameter convention needed by an LLVM-hosted compiler.

## Test truthfulness

Compiler contracts are executable specs, not prose with a PASS string. A `.jyt` file under `specs/language` must contain at least one parsed spec block; spec blocks contain only expectation metadata; positive specs fail on undeclared stderr. `test/regression_spec_observability.sh` pins those rules and dual-pipe capture. Backend-specific behavior belongs in a small executable language/backend micro-spec or in this compiler-contract directory, never hidden inside an ignored spec body.
