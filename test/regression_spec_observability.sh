#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="build/regression-spec-observability"
rm -rf "$OUT"
mkdir -p "$OUT"

cat > "$OUT/no_spec.jyt" <<'HEY'
program
  says 'not observed'
end
HEY
if ./bin/jayotee test "$OUT/no_spec.jyt" >"$OUT/no_spec.out" 2>"$OUT/no_spec.err"; then
  echo "spec observability regression: zero-spec file unexpectedly passed" >&2
  exit 1
fi
grep -F 'test file contains no spec block' "$OUT/no_spec.err" >/dev/null

cat > "$OUT/executable_inside_spec.jyt" <<'HEY'
spec "body must not be ignored"
  let hidden = true
end
program
  says 'hidden'
end
HEY
if ./bin/jayotee test "$OUT/executable_inside_spec.jyt" >"$OUT/spec_body.out" 2>"$OUT/spec_body.err"; then
  echo "spec observability regression: executable spec body unexpectedly passed" >&2
  exit 1
fi
grep -F 'executable statement inside declarative spec block' "$OUT/spec_body.err" >/dev/null

cat > "$OUT/unexpected_stderr.jyt" <<'HEY'
spec "unexpected stderr fails"
  expect stdout "ok\n"
end
program
  says 'ok'
  warn 'noise'
end
HEY
if ./bin/jayotee test "$OUT/unexpected_stderr.jyt" >"$OUT/unexpected.out" 2>"$OUT/unexpected.err"; then
  echo "spec observability regression: unexpected stderr was ignored" >&2
  exit 1
fi
grep -F 'unexpected stderr: noise' "$OUT/unexpected.err" >/dev/null

cat > "$OUT/expected_stderr.jyt" <<'HEY'
spec "declared stderr passes"
  expect stdout "ok\n"
  expect stderr "noise\n"
end
program
  says 'ok'
  warn 'noise'
end
HEY
./bin/jayotee test "$OUT/expected_stderr.jyt" >"$OUT/expected.out" 2>"$OUT/expected.err"
grep -F 'PASS: declared stderr passes' "$OUT/expected.out" >/dev/null
test ! -s "$OUT/expected.err"

cat > "$OUT/dual_pipe_pressure.jyt" <<'HEY'
spec "stdout and stderr are drained concurrently"
  expect stderr "err-0"
end
program
  let i = 0
  while i < 10000
    says 'out-' + i
    warn 'err-' + i
    set i = i + 1
  end
end
HEY
./bin/jayotee test "$OUT/dual_pipe_pressure.jyt" >"$OUT/dual_pipe.out" 2>"$OUT/dual_pipe.err"
grep -F 'PASS: stdout and stderr are drained concurrently' "$OUT/dual_pipe.out" >/dev/null
test ! -s "$OUT/dual_pipe.err"

./bin/jayotee tools/check_spec_observability.jyt >"$OUT/source_audit.out"
grep -F 'spec source observability audit ok' "$OUT/source_audit.out" >/dev/null

printf 'spec observability regression ok\n'
