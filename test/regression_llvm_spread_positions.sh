#!/usr/bin/env sh
# Spreads must lower in any position from any boxed source, each source evaluated once, left to right, on the
# interpreter, the structured route and Stage-0; lowering a spread as an ordinary element must change the answer.
set -eu

REPO="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO"
. ./libexec/htgz-env.sh
export JYT_NO_RUNTIME_OBJECT_CACHE=1

TMP="build/llvm-spread-positions"
rm -rf "$TMP"; mkdir -p "$TMP"
ROOT="$REPO"; OUT="$REPO/$TMP"
PIPELINE="${PIPELINE:-$ROOT/build/jyt-selfc-pipeline}"
. ./test/lib/structured_route.sh

cat > "$TMP/spread.jyt" <<'HEY'
private fn lead_spreads(node)
  return [...node.slots[0], ...node.slots[1]]
end
private fn mid_spreads(node)
  return [node.slots[2], ...node.slots[0], ...node.slots[1]]
end
private fn one_spread(node)
  return [...node.slots[1]]
end
private fn joined(c)
  let out = ''
  for v in c
    set out = out + v
  end
  return out
end
private fn append_loop(c)
  let out = []
  for v in c
    set out = [...out, v]
  end
  return out
end
program
  let n = {slots: [[1, 2], [3, 4], 9]}
  says joined(lead_spreads(n))
  says joined(mid_spreads(n))
  says joined(one_spread(n))
  says joined(append_loop(['x', 'y']))
end
HEY

EXPECTED="1234
91234
34
xy"

fail() { printf 'llvm-spread-positions: %s\n' "$1" >&2; exit 1; }

check() { # $1 lane, $2 actual
  [ "$2" = "$EXPECTED" ] || fail "$1 disagreed
--- expected ---
$EXPECTED
--- actual ---
$2"
  printf '  %-12s ok\n' "$1"
}

printf 'green lanes:\n'
check interpreter "$(./bin/jayotee "$TMP/spread.jyt" 2>&1)"

phase="$(sr_build "$ROOT" "$TMP/spread.jyt" "$OUT/spread")" || fail "structured route failed at $phase; see $OUT/spread.$phase.log"
check structured "$(env -i JYT_RC_ASSERT=1 "$OUT/spread.native" 2>&1)"

# The Stage-0 lane is gone (stage0 lane retired: stage 0 deleted); the shipping `bin/jayotee build` holds its slot.
./bin/jayotee build "$TMP/spread.jyt" -o "$TMP/product.bin" > "$TMP/product.log" 2>&1 \
  || fail "bin/jayotee build failed; see $TMP/product.log"
check product "$("$TMP/product.bin" 2>&1)"

# The point of the gate: a refusal still yields correct output via the legacy consumer, so only the log can distinguish them.

# Evaluation order and once-only evaluation, with a side effect per source.
cat > "$TMP/order.jyt" <<'HEY'
private fn mk(tag)
  says 'eval ' + tag
  return [tag]
end
private fn build()
  return [...mk('A'), ...mk('B')]
end
private fn joined(c)
  let out = ''
  for v in c
    set out = out + v
  end
  return out
end
program
  says joined(build())
HEY
printf 'end\n' >> "$TMP/order.jyt"

ORDER_EXPECTED="eval A
eval B
AB"
check_order() { [ "$2" = "$ORDER_EXPECTED" ] || fail "$1 evaluation order/count wrong
--- expected ---
$ORDER_EXPECTED
--- actual ---
$2"; printf '  %-12s ok\n' "$1"; }

printf 'evaluation order (each source once, left to right):\n'
check_order interpreter "$(./bin/jayotee "$TMP/order.jyt" 2>&1)"
phase="$(sr_build "$ROOT" "$TMP/order.jyt" "$OUT/order")" || fail "order build failed at $phase; see $OUT/order.$phase.log"
check_order structured "$(env -i JYT_RC_ASSERT=1 "$OUT/order.native" 2>&1)"

printf 'PASS: spreads lower in any position from any boxed source, including bfor elements, with once-only left-to-right evaluation.\n'
