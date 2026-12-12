#!/usr/bin/env bash
# Output a program printed before a failure reaches the reader before the failure's diagnostic,
# even when stdout is a pipe (block-buffered) and stderr is not. Every fail-fast exit -- `fail`,
# an uncaught runtime error, an actor stopped by a runtime error -- flushes stdout before its first
# stderr byte. Lanes: the native binary from `hey build` and the interpreter (`hey FILE`, proved by its
set -euo pipefail
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
for v in $(env | grep -oE '^HEY_[A-Z0-9_]+' || true); do unset "$v"; done

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HEY="${HEY:-$ROOT/build/jayotee}"
[[ -x "$HEY" ]] || { echo "gate_fail_fast_stdout_order: missing $HEY (run make all)" >&2; exit 1; }
[[ -x "$HEY_RUN" ]] || { echo "gate_fail_fast_stdout_order: missing $HEY_RUN (run make all)" >&2; exit 1; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-fail-order.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

cat > "$WORK/fail.jyt" <<'HEY'
program
  says "one"
  says "two"
  fail "boom"
end
HEY
printf 'one\ntwo\nhey error: boom\n' > "$WORK/fail.expected"

cat > "$WORK/divide.jyt" <<'HEY'
fn divide(a, b)
  return a / b
end

program
  says "one"
  says divide(1, 0)
end
HEY
printf 'one\nhey error: arithmetic: / by zero\n' > "$WORK/divide.expected"

cat > "$WORK/actor.jyt" <<'HEY'
actor Breaks
  receive message
  fail "actor boom"
end

program
  says "one"
  let worker = spawn Breaks
  send worker, 'go'
  join worker
  says "two"
end
HEY
printf 'one\nhey error: actor boom\nhey: actor Breaks (pid PID) stopped by a runtime error\ntwo\n' > "$WORK/actor.expected"

cat > "$WORK/warn.jyt" <<'HEY'
program
  says "one"
  warn "careful"
  says "two"
end
HEY
printf 'one\ncareful\ntwo\n' > "$WORK/warn.expected"

failures=0
check() {
  local lane="$1" name="$2" actual="$3"
  # Keep only the lines the cell is about: source-location trailers are not part of the order contract.
  grep -v '^  at ' "$actual" | sed -E 's/\(pid [0-9]+\)/(pid PID)/' > "$actual.order"
  if ! cmp -s "$WORK/$name.expected" "$actual.order"; then
    echo "FAIL $lane $name: stdout and stderr are out of order through a pipe" >&2
    diff "$WORK/$name.expected" "$actual.order" >&2 || true
    failures=$((failures + 1))
  else
    echo "ok $lane $name"
  fi
}

for name in fail divide actor warn; do
  "$HEY" build "$WORK/$name.jyt" -o "$WORK/$name.bin" > "$WORK/$name.build" 2>&1 || {
    echo "FAIL native $name: build failed" >&2; cat "$WORK/$name.build" >&2; failures=$((failures + 1)); continue;
  }
  # `| cat` makes stdout a pipe, the case where stdio block-buffers it.
  { "$WORK/$name.bin" 2>&1 || true; } | cat > "$WORK/$name.native"
  check native "$name" "$WORK/$name.native"
  { "$HEY_RUN" "$WORK/$name.jyt" 2>&1 || true; } | cat > "$WORK/$name.interp"
  check interpret "$name" "$WORK/$name.interp"
done

[[ "$failures" -eq 0 ]] || { echo "gate_fail_fast_stdout_order: $failures cell(s) failed" >&2; exit 1; }
echo "gate_fail_fast_stdout_order: PASS"
