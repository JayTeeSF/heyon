#!/usr/bin/env sh
# COVERAGE RATCHET over arithmetic_ledger.tsv: a recorded gap stays green, a row that CHANGES in EITHER direction fails (a silent fix invalidates the ledger too), and the compiled column must keep coming from `hey build` (the product compiler; it was `heyc build` before stage 0 was deleted) — never `build-mir --backend llvm`, which is the NATIVE emitter and has read green while the shipping lane was broken.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
LEDGER="test/fixtures/conformance/arithmetic_ledger.tsv"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM

RECORD=0
if [ "${1:-}" = "--record" ]; then
  RECORD=1
fi

# Keep preludes few and shared: a per-row prelude would make the ledger a program rather than a table.
prelude() {
  case "$1" in
    none) : ;;
    params)
      cat <<'HEY'
fn add_p(a, b)
  return a + b
end
fn sub_p(a, b)
  return a - b
end
fn mul_p(a, b)
  return a * b
end
fn div_p(a, b)
  return a / b
end
fn mod_p(a, b)
  return a % b
end
fn lt_p(a, b)
  return a < b
end
fn gt_p(a, b)
  return a > b
end
fn eq_p(a, b)
  return a == b
end
fn id_p(a)
  return a
end
HEY
      ;;
    mixed)
      cat <<'HEY'
fn pick(n)
  if n > 0
    return 1
  end
  return true
end
HEY
      ;;
    array) : ;;
    map) : ;;
    json) printf "import 'stdlib:Json'\n" ;;
    *) echo "unknown prelude key: $1" >&2; exit 1 ;;
  esac
}

setup_line() {
  case "$1" in
    array) printf '  let arr = [2.5, 1.5]\n  let iarr = [7, 2]\n' ;;
    map) printf "  let fmap = { 'k': 2.5 }\n  let imap = { 'a': 7, 'b': 2 }\n" ;;
    json) printf "  let pinf = Json.decode('1e999')\n  let nan = pinf - pinf\n" ;;
    *) : ;;
  esac
}

# Normalize one lane's result into the ledger's observed-result encoding.
normalize() {
  # $1 = stdout file, $2 = stderr file, $3 = exit status
  if [ "$3" -eq 0 ]; then
    head -1 "$1"
  else
    printf 'ERR(%s)\n' "$(head -1 "$2" | sed -E 's/^hey error: //; s/^.*:[0-9]+:[0-9]+: error: //')"
  fi
}

run_case_dir() {
  # $1 = row dir, $2 = prelude key, $3 = expr; writes obs_i and obs_c files
  rdir="$1"
  mkdir -p "$rdir"
  src="$rdir/case.jyt"
  prelude "$2" > "$src"
  printf 'program\n' >> "$src"
  setup_line "$2" >> "$src"
  printf '  says %s\n' "$3" >> "$src"
  printf 'end\n' >> "$src"

  set +e
  ./bin/jayotee "$src" > "$rdir/i.out" 2> "$rdir/i.err" < /dev/null
  ist=$?
  ./bin/jayotee build "$src" -o "$rdir/case.bin" > "$rdir/b.log" 2>&1 < /dev/null
  bst=$?
  set -e
  normalize "$rdir/i.out" "$rdir/i.err" "$ist" > "$rdir/obs_i"
  if [ "$bst" -ne 0 ]; then
    printf 'BUILD-REFUSED\n' > "$rdir/obs_c"
  else
    set +e
    "$rdir/case.bin" > "$rdir/c.out" 2> "$rdir/c.err" < /dev/null
    cst=$?
    set -e
    normalize "$rdir/c.out" "$rdir/c.err" "$cst" > "$rdir/obs_c"
  fi
}

matches() {
  # $1 observed, $2 recorded.
  [ "$1" = "$2" ]
}

invariant_violation() {
  # $1 status, $2 interp, $3 compiled, $4 ruby -> echoes a reason, or nothing
  case "$1" in
    WORKS)
      [ "$2" != "$3" ] && { echo "WORKS but the lanes disagree"; return; }
      [ "$4" != "-" ] && [ "$2" != "$4" ] && { echo "WORKS but Hey answers '$2' and Ruby '$4'"; return; }
      ;;
    DIFFERS-FROM-RUBY)
      [ "$2" != "$3" ] && { echo "DIFFERS-FROM-RUBY but the lanes ALSO disagree; this is a LANE-DIVERGENCE"; return; }
      [ "$4" = "-" ] && { echo "DIFFERS-FROM-RUBY with no Ruby answer recorded"; return; }
      [ "$2" = "$4" ] && { echo "DIFFERS-FROM-RUBY but Hey and Ruby agree; promote to WORKS"; return; }
      ;;
    LANE-DIVERGENCE)
      [ "$2" != "$3" ] || { echo "LANE-DIVERGENCE but the lanes AGREE; the defect is fixed -- close the row"; return; }
      ;;
    MISSING)
      # Both lanes refuse when the compiled lane refuses at build time and the interpreter fails when it runs.
      if [ "$2" != "$3" ]; then case "$2:$3" in ERR\(*:BUILD-REFUSED) : ;; *) echo "MISSING but the lanes disagree; this is a LANE-DIVERGENCE"; return;; esac; fi
      case "$2" in ERR\(*|BUILD-REFUSED) : ;; *) echo "MISSING but Hey answered '$2'; promote it";; esac
      ;;
    UNTESTED) : ;;
    *) echo "unknown STATUS '$1'" ;;
  esac
  # MUST end 0: every arm above ends on a `[ ]` that returns 1 for a WELL-FORMED row, and the caller's `$(...)` inherits it, so under `set -e` a valid row would kill the script.
  return 0
}

total=0; ok=0; drift=0; bad=0; untested=0
xdiv=0; xruby=0; xmiss=0
drifted=""
recorded="$work/recorded.tsv"
: > "$recorded"

max_jobs="${HEY_ARITH_JOBS:-16}"
running_jobs=0
row_idx=0
while IFS= read -r line <&3; do
  row_idx=$((row_idx + 1))
  case "$line" in
    ''|'#'*) continue ;;
  esac
  status="$(printf '%s' "$line" | cut -f1)"
  [ "$status" = "UNTESTED" ] && continue
  pkey="$(printf '%s' "$line" | cut -f3)"
  expr="$(printf '%s' "$line" | cut -f4)"
  run_case_dir "$work/row.$row_idx" "$pkey" "$expr" < /dev/null &
  running_jobs=$((running_jobs + 1))
  if [ "$running_jobs" -ge "$max_jobs" ]; then
    wait
    running_jobs=0
  fi
done 3< "$LEDGER"
wait

row_idx=0
while IFS= read -r line <&3; do
  row_idx=$((row_idx + 1))
  case "$line" in
    ''|'#'*)
      # --record carries comments and blanks through verbatim; keep the `if` rather than `[ ] && ...`, whose nonzero status ends the read loop on the FIRST comment line under `set -e`.
      if [ "$RECORD" -eq 1 ]; then
        printf '%s\n' "$line" >> "$recorded"
      fi
      continue
      ;;
  esac
  status="$(printf '%s' "$line" | cut -f1)"
  case_id="$(printf '%s' "$line" | cut -f2)"
  pkey="$(printf '%s' "$line" | cut -f3)"
  expr="$(printf '%s' "$line" | cut -f4)"
  exp_i="$(printf '%s' "$line" | cut -f5)"
  exp_c="$(printf '%s' "$line" | cut -f6)"
  ruby="$(printf '%s' "$line" | cut -f7)"
  total=$((total + 1))

  if [ "$status" = "UNTESTED" ]; then
    untested=$((untested + 1))
    if [ "$RECORD" -eq 1 ]; then
      printf '%s\n' "$line" >> "$recorded"
    fi
    continue
  fi

  OBS_I="$(cat "$work/row.$row_idx/obs_i")"
  OBS_C="$(cat "$work/row.$row_idx/obs_c")"

  if [ "$RECORD" -eq 1 ]; then
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$status" "$case_id" "$pkey" "$expr" "$OBS_I" "$OBS_C" "$ruby" >> "$recorded"
    continue
  fi

  if matches "$OBS_I" "$exp_i" && matches "$OBS_C" "$exp_c"; then
    :
  else
    drift=$((drift + 1))
    drifted="$drifted
  DRIFT $case_id: \`$expr\`
        recorded  interp=$exp_i  compiled=$exp_c
        observed  interp=$OBS_I  compiled=$OBS_C"
    continue
  fi

  why="$(invariant_violation "$status" "$exp_i" "$exp_c" "$ruby")"
  if [ -n "$why" ]; then
    bad=$((bad + 1))
    drifted="$drifted
  MISLABELLED $case_id ($status): $why"
    continue
  fi

  ok=$((ok + 1))
  case "$status" in
    LANE-DIVERGENCE) xdiv=$((xdiv + 1)) ;;
    DIFFERS-FROM-RUBY) xruby=$((xruby + 1)) ;;
    MISSING) xmiss=$((xmiss + 1)) ;;
  esac
done 3< "$LEDGER"

if [ "$RECORD" -eq 1 ]; then
  cp "$recorded" "$LEDGER"
  echo "arith conformance ledger RE-RECORDED into $LEDGER -- read every changed line before committing" >&2
  exit 0
fi

if [ "$drift" -ne 0 ] || [ "$bad" -ne 0 ]; then
  echo "ARITHMETIC CONFORMANCE LEDGER IS OUT OF DATE:$drifted" >&2
  echo "" >&2
  echo "A drift is EITHER a regression OR a fix. Both invalidate the ledger and" >&2
  echo "both need a human: re-run with --record, then read every changed line." >&2
  exit 1
fi

# A battery that has quietly emptied itself reads identical to one that passes, so assert it still holds rows.
[ "$total" -ge 60 ] || { echo "arith ledger holds only $total rows; it was written with far more" >&2; exit 1; }
# Zero remaining divergences is valid. The adversarial driver contract proves
# the compiled lane is measured by requiring deliberately wrong answers to fail.

printf 'arith conformance ledger ok rows=%s accounted=%s lane_divergence=%s differs_from_ruby=%s missing=%s untested=%s compiled_lane=hey-build\n' \
  "$total" "$ok" "$xdiv" "$xruby" "$xmiss" "$untested"
