# Text module conformance

`test/gate_text_module_contract.sh` qualifies every public `Text` member against
literal expectations in `cases.json`. The inventory is the 38 public declarations
in `stdlib/Text.jyt` and their declared exposures. Expected values and diagnostics
come from that source, `stdlib/Result.jyt`, and the runtime primitives those bodies
call. The runner never uses interpreter output to manufacture expected output.

Every member has a direct baseline and a generic `Value` argument control. Generic
controls print one marker per child argument; exact stdout requires each child to
execute once, in source order. Cases also cover byte offsets, Unicode, empty and
boundary values, accepted Bytes, strict invalid domains, and intentional rendering
or early-return branches in archived Hey bodies. Arbitrary value receiver methods
are not Text exposures: there are no Text provider receiver protocol rows.

The full gate runs the interpreter, then builds
through `bin/jayotee build` (the product compiler, which has no fallback; formerly `bin/heyc build`).
Valid programs must
build and match their literal assertions and stdout.
Invalid programs must produce their specific semantic diagnostic with exit 70 and
exact child-effect stdout; a compiler semantic refusal is accepted only with that
diagnostic and no binary or LLVM artifact. Signals, timeouts, unknown calls and
unrelated compiler failures never satisfy a rejection case.

Valid programs are grouped to limit compilation overhead. A failed aggregate is
rerun case by case, retaining both aggregate and isolated receipts. Invalid programs
are isolated because a semantic failure terminates execution. Every command has
separate stdout, stderr and a JSON exit/signal receipt. The final report records the
case manifest hash, exact selection, member coverage and mode.

Useful options:

- `--out DIR`: retain generated source, literal stdout oracles and receipts there.
- `--reference-only`: validate interpreter behavior without building any product.
- `--prepare-only`: check inventory and generate fixtures without invoking Hey.
- `--member NAME` / `--case REGEX`: investigate a bounded selection.
- `--group-size N` / `--timeout SECONDS`: control serial grouping and command bounds.

Only the full, unfiltered public-product run is a release gate. Preparation,
reference-only runs and filtered runs explicitly report `release_gate=false`.
Run with a pinned checkout environment; inherited Hey falsification switches are
removed by the runner. The caller coordinates build/test concurrency.

## Combined correctness release scope

The release matrix has 327 cases across all 38 Text members. The maintainer
requires the original import/decode cases in the next combined correctness
release. Their unchanged literal oracles and constructor guards also remain
in separate regression fixtures, which are independently required.

- `upper-adopted-bare`: `test/fixtures/resolution/exposing_text_upper_interpreter.jyt`.

- `slice-embedded-nul`: `test/fixtures/compiler/bytes_decode_nul_slice.jyt`.

- `words-embedded-nul`: `test/fixtures/compiler/bytes_decode_nul_words.jyt`.

The import repair must project the existing scoped resolver authority into the
evaluator. NUL decode needs length-preserving MIR physical storage and forwarding.
All 38 Text functions and all 327 cases must pass the complete unfiltered
public product gate. Component evidence does not qualify the release.
