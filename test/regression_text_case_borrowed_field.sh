#!/usr/bin/env sh
# Regression test: Text.lower / Text.upper (no-op fast path) and Streams.fold_lines
# must never call jyt_llvm_box_retain on a borrowed interior container slot or
# read-only immortal sentinel. Verified under MallocScribble=1 and JYT_RC_ASSERT=1
# in jayotee run, jayotee build (default ThinLTO), and JYT_THINLTO=0 jayotee build.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="${TEXT_CASE_BORROW_WORK:-$ROOT/build/regression-text-case-borrowed-field}"
rm -rf "$WORK"
mkdir -p "$WORK"
fail() { echo "regression_text_case_borrowed_field: RED: $*" >&2; exit 1; }

cat >"$WORK/repro.jyt" <<'JYT'
import 'stdlib:Text'
import 'stdlib:Streams'
import 'stdlib:Files'

fn run_indirect_fold(path, use_missing, cb)
  let opened = Files.open(path, 'read')
  let handle = opened.value
  let obj = {acc: 'seed', other: 1}
  let res = nil
  if use_missing
    set res = Streams.fold_lines(obj.missing, handle, 1024, 100, cb)
  else
    set res = Streams.fold_lines(obj.acc, handle, 1024, 100, cb)
  end
  let _closed = Files.close(handle)
  if obj.acc != 'seed'
    fail 'borrowed fold acc corrupted: ' + to_s(obj.acc)
  end
  return res.value.value
end

fn check_last_use_lower()
  let obj = {host: 'www.youtube.com'}
  let h0 = obj.host
  let lo = Text.lower(obj.host)
  if h0 != 'www.youtube.com' or lo != 'www.youtube.com'
    fail 'last-use lower mismatch'
  end
  return lo
end

fn check_last_use_upper()
  let obj = {code: 'ABC'}
  let c0 = obj.code
  let up = Text.upper(obj.code)
  if c0 != 'ABC' or up != 'ABC'
    fail 'last-use upper mismatch'
  end
  return up
end

program
  # 1. Exact last-use borrowed object field repros (already lower / already upper)
  let lo_last = check_last_use_lower()
  let up_last = check_last_use_upper()

  # 2. Repeated loop over borrowed object fields and array elements
  let obj = {host: 'www.youtube.com', code: 'ABC', mixed: 'WwW.YouTube.CoM'}
  let arr = ['www.youtube.com', 'ABC']
  let i = 0
  while i < 64
    let lo = Text.lower(obj.host)
    let up = Text.upper(obj.code)
    let lo_arr = Text.lower(arr[0])
    let up_arr = Text.upper(arr[1])
    let lo_mix = Text.lower(obj.mixed)
    if lo != 'www.youtube.com' or obj.host != 'www.youtube.com'
      fail 'loop lower mismatch at ' + to_s(i)
    end
    if up != 'ABC' or obj.code != 'ABC'
      fail 'loop upper mismatch at ' + to_s(i)
    end
    if lo_arr != 'www.youtube.com' or up_arr != 'ABC' or lo_mix != 'www.youtube.com'
      fail 'array/mixed case mismatch at ' + to_s(i)
    end
    set i = i + 1
  end

  # 3. Streams.fold_lines with borrowed object field + missing (immortal nil) field
  let sample_path = 'sample_lines.txt'
  let _w = Files.write_text(sample_path, "one\ntwo\n")
  let cb = fn (acc, line)
    if acc == nil
      return 'nil:' + line
    end
    return acc + ':' + line
  end
  let f_indirect = run_indirect_fold(sample_path, false, cb)
  let f_missing_indirect = run_indirect_fold(sample_path, true, cb)

  # Direct inline lambda fold with borrowed field + missing field
  let o1 = Files.open(sample_path, 'read')
  let d_obj = {acc: 'init', other: 2}
  let f_direct = Streams.fold_lines(d_obj.acc, o1.value, 1024, 100, fn (acc, line)
    return acc + ':' + line
  end)
  let _c1 = Files.close(o1.value)

  let o2 = Files.open(sample_path, 'read')
  let m_obj = {other: 3}
  let f_missing_direct = Streams.fold_lines(m_obj.missing, o2.value, 1024, 100, fn (acc, line)
    if acc == nil
      return 'nil:' + line
    end
    return acc + ':' + line
  end)
  let _c2 = Files.close(o2.value)

  if d_obj.acc != 'init'
    fail 'direct fold acc corrupted'
  end

  says lo_last
  says up_last
  says obj.host
  says obj.code
  says f_indirect
  says f_missing_indirect
  says f_direct.value.value
  says f_missing_direct.value.value
end
JYT

EXPECTED="www.youtube.com
ABC
www.youtube.com
ABC
seed:one:two
nil:one:two
init:one:two
nil:one:two"

check_output() {
  label="$1"
  rc="$2"
  out_file="$3"
  err_file="$4"
  [ "$rc" -eq 0 ] || fail "$label: expected exit 0, got $rc (stderr: $(cat "$err_file"))"
  got="$(cat "$out_file")"
  if [ "$got" != "$EXPECTED" ]; then
    fail "$label: output mismatch: got [$got]"
  fi
}

# 1. jayotee run under MallocScribble=1 and JYT_RC_ASSERT=1
rc=0
(cd "$WORK" && MallocScribble=1 JYT_RC_ASSERT=1 "$ROOT/bin/jayotee" run "$WORK/repro.jyt") >"$WORK/run.out" 2>"$WORK/run.err" || rc=$?
check_output "jayotee run (MallocScribble+RC_ASSERT)" "$rc" "$WORK/run.out" "$WORK/run.err"

# 2. jayotee build (default ThinLTO ON on Darwin)
"$ROOT/bin/jayotee" build "$WORK/repro.jyt" -o "$WORK/repro_lto" >"$WORK/build_lto.log" 2>&1 \
  || { cat "$WORK/build_lto.log" >&2; fail "jayotee build (default ThinLTO) failed"; }
rc=0
(cd "$WORK" && MallocScribble=1 JYT_RC_ASSERT=1 "$WORK/repro_lto") >"$WORK/lto.out" 2>"$WORK/lto.err" || rc=$?
check_output "jayotee build ThinLTO (MallocScribble+RC_ASSERT)" "$rc" "$WORK/lto.out" "$WORK/lto.err"

# 3. jayotee build with JYT_THINLTO=0
JYT_THINLTO=0 "$ROOT/bin/jayotee" build "$WORK/repro.jyt" -o "$WORK/repro_nolto" >"$WORK/build_nolto.log" 2>&1 \
  || { cat "$WORK/build_nolto.log" >&2; fail "jayotee build (JYT_THINLTO=0) failed"; }
rc=0
(cd "$WORK" && MallocScribble=1 JYT_RC_ASSERT=1 "$WORK/repro_nolto") >"$WORK/nolto.out" 2>"$WORK/nolto.err" || rc=$?
check_output "jayotee build no-ThinLTO (MallocScribble+RC_ASSERT)" "$rc" "$WORK/nolto.out" "$WORK/nolto.err"

echo "regression_text_case_borrowed_field: PASS (run + ThinLTO + no-ThinLTO under MallocScribble=1 JYT_RC_ASSERT=1)"
