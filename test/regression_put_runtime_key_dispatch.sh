#!/bin/sh
# put dispatches on the runtime value: the untyped helper, the arithmetic index, the static routes (put_key_*,
# put_index_*) and the licensed in-place store must all answer like the interpreter (the oracle, proved by its lane
# receipt). History: this gate also asserted the SHIM CHOICE in IR emitted by `heyc build-mir` (a value-only
# assertion is blind to a static route moving to put_value); that half was a stage-0 IR grep and is deleted with
# stage 0 (stage0 lane retired: stage 0 deleted).
set -u
cd "$(dirname "$0")/.."
ROOT=$(pwd)
OUT="${TMPDIR:-/tmp}/put_runtime_key_dispatch.$$"
rm -rf "$OUT"; mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
RC=0
fail() { echo "FAIL: $*"; RC=1; }
pass() { echo "PASS: $*"; }

# ---- fixtures ---------------------------------------------------------------
cat > "$OUT/helper.jyt" <<'EOF'
fn store(arr, idx, val)
  return put(arr, idx, val)
end
program
  let a = [10, 20, 30, 40]
  set a = store(a, 1, 99)
  says '' + a[0] + ',' + a[1] + ',' + a[2] + ',' + a[3]
end
EOF

cat > "$OUT/modulo.jyt" <<'EOF'
program
  let a = [0, 0, 0, 0]
  let i = 0
  while i < 8
    set a = put(a, i % 4, i)
    set i = i + 1
  end
  says '' + a[0] + ',' + a[1] + ',' + a[2] + ',' + a[3]
end
EOF

cat > "$OUT/controls.jyt" <<'EOF'
program
  let o = {'a': 1}
  set o = put(o, 'b', 2)
  let arr = [0, 1, 2, 3]
  set arr = put(arr, 0, 7)
  let at = 1
  set arr = put(arr, at, 9)
  says to_json(o) + to_json(arr)
end
EOF

cat > "$OUT/licensed.jyt" <<'EOF'
program
  let acc = []
  let s = 0
  while s < 8
    set acc = push(acc, 0)
    set s = s + 1
  end
  let i = 0
  let slot = 0
  while i < 64
    set acc = put(acc, slot, i)
    set slot = slot + 1
    if slot > 7
      set slot = 0
    end
    set i = i + 1
  end
  says '' + acc[0]
end
EOF

# Build through the product (`bin/jayotee build`). The SHIM-CHOICE half of this gate (ir_has/ir_lacks/fn_has/fn_lacks
# over the IR `heyc build-mir` emitted) was a grep of stage-0-emitted IR and is deleted with stage 0; the product
# exposes no typed record of the put shim it selected, so only the value half remains (see the header).
build_app() { # $1 = fixture stem
  _s="$1"
  ./bin/jayotee build "$OUT/$_s.jyt" -o "$OUT/$_s.bin" > "$OUT/$_s.build.log" 2>&1
  [ $? -eq 0 ] || { fail "$_s: bin/jayotee build failed"; tail -3 "$OUT/$_s.build.log" | sed 's/^/    | /'; return 1; }
  [ -x "$OUT/$_s.bin" ] || { fail "$_s: no executable built -- a check that cannot run is not a check that passed"; return 1; }
  return 0
}

# Compares the compiled binary against the ORACLE lane on the same source.
oracle_agrees() { # $1=stem
  _s="$1"
  ./bin/jayotee "$OUT/$_s.jyt" > "$OUT/$_s.oracle.out" 2> "$OUT/$_s.oracle.err"; _orc=$?
  "$OUT/$_s.bin" > "$OUT/$_s.compiled.out" 2> "$OUT/$_s.compiled.err"; _crc=$?
  if [ "$_orc" -ne 0 ]; then
    fail "$_s: ORACLE lane failed rc=$_orc"; sed 's/^/    | /' "$OUT/$_s.oracle.err"; return 1
  fi
  if [ "$_crc" -ne 0 ]; then
    fail "$_s: compiled lane failed rc=$_crc"; sed 's/^/    | /' "$OUT/$_s.compiled.err"; return 1
  fi
  [ -s "$OUT/$_s.oracle.out" ] || { fail "$_s: oracle produced NO OUTPUT — that is a failure, not a zero"; return 1; }
  if cmp -s "$OUT/$_s.oracle.out" "$OUT/$_s.compiled.out"; then
    pass "$_s: compiled lane agrees with the oracle ($(cat "$OUT/$_s.compiled.out" | tr '\n' ' '))"
  else
    fail "$_s: compiled lane DISAGREES with the oracle"
    echo "    oracle  : $(cat "$OUT/$_s.oracle.out" | tr '\n' ' ')"
    echo "    compiled: $(cat "$OUT/$_s.compiled.out" | tr '\n' ' ')"
  fi
}

# Both lanes answering the same wrong value would agree, so the two integer fixtures are also pinned (RED control).
pinned() { # $1=stem $2=expected stdout line
  if [ "$(cat "$OUT/$1.compiled.out" 2>/dev/null)" = "$2" ]; then pass "$1: answers the pinned $2"; else fail "$1: expected the pinned $2"; fi
}

echo "== g16: put dispatches on the runtime value =="

# ---- 1. THE HELPER CASE: the defect itself ----------------------------------
build_app helper && oracle_agrees helper && pinned helper 10,99,30,40

# ---- 2. THE ARITHMETIC INDEX: was a hard build failure ----------------------
build_app modulo && oracle_agrees modulo && pinned modulo 4,5,6,7

# ---- 3. THE CONTROLS: statically-known routes still answer correctly --------
build_app controls && oracle_agrees controls

# ---- 4. THE S3 LICENCE: the licensed in-place accumulator still answers correctly
build_app licensed && oracle_agrees licensed

if [ "$RC" -eq 0 ]; then
  echo "g16 put-runtime-key-dispatch: ALL CHECKS PASSED"
else
  echo "g16 put-runtime-key-dispatch: FAILURES PRESENT"
fi
exit $RC
