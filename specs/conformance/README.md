# Hey language conformance suite

This directory is the portable, backend-opaque contract for independent Hey
implementations. It specifies only source acceptance or rejection and behavior
observable by a program's caller. It does **not** require canonical typed IR,
LLVM, C, the official runtime layout, or any repository-specific compiler
architecture.

## Files

- `schema.json` defines the machine-readable manifest shape.
- `manifest.json` lists the versioned fixtures.
- `core/` contains accepted source programs.
- `negative/` contains source programs that every implementation must reject.

## Adapter

Provide an executable with this interface:

```text
ADAPTER build SOURCE OUTPUT
```

A successful build exits zero and creates an executable at `OUTPUT`. A rejected
source exits nonzero. The bundled runner invokes successful outputs with the
manifest arguments and compares stdout, stderr, and exit status exactly.

```sh
./bin/subcmds/hey-conformance --adapter ./my-hey-adapter
```

An implementation may own any parser, optimizer, runtime, bytecode, or native
backend. Compiler interoperability under `specs/compiler/` is optional and is
not part of language conformance.

## Official repository adapters

The bundled runner currently exercises `native-c`, `native-shared-llvm`, `selfhost-shared-llvm`, and `selfhost-llvm-shared-llvm`. These names describe repository test adapters only; they are not part of the portable manifest or language contract.
