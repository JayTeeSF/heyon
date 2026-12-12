#!/usr/bin/env sh
# The per-message epilogue must release body slots only -- never a param, state or the receive alias -- and must null each slot it releases; the EPILOGUE class must stay non-empty, so a fix that deleted it and left only arith carriers still fails.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="build/regression-actor-epilogue-release"
rm -rf "$OUT" "$OUT".* 2>/dev/null || true
mkdir -p build

fail() { printf 'actor epilogue release regression FAILED: %s\n' "$1" >&2; exit 1; }

# -- 1. pooled/step path: param + state + conditionally-declared body local ----
./bin/jayotee build --keep-ir test/fixtures/compiler/actor_epilogue_release.jyt -o "$OUT-step" >/dev/null
step_out="$("$OUT-step")"
test -n "$step_out" || fail 'step fixture produced no output'
expected_step='add 2
L 2
L 2
add 3
L 5
L 5'
test "$step_out" = "$expected_step" || fail "step fixture output wrong: $step_out"

# In Pure-IR SSA-MIR, every boxed SSA register tracked in the frame cleanup record (%cslot_K = alloca ptr)
# is initialized to null before jyt_frame_cleanup_push, never aliases the incoming %arg0 message (which the
# step wrapper @__hey_actor_step_* owns and releases once), and nulls its %cslot_K before jyt_llvm_release_value_ptr
# so neither unwinding nor subsequent actor messages can double-free a released pointer.
cslot_reset_audit() {
  awk -v fn="$1" '
    index($0, "define i64 " fn "(ptr %arg0)") == 1 { inf = 1; next }
    inf && /^}/ { inf = 0 }
    inf && /^  %cslot_[0-9]+ = alloca ptr/ {
      pend = $1; nulled[pend] = 0; next
    }
    inf && pend != "" && index($0, "  store ptr null, ptr " pend ",") == 1 { nulled[pend] = 1; pend = ""; next }
    inf { pend = "" }
    inf && /^[A-Za-z_.0-9]+:$/ { delete held }
    inf && /^  store ptr %[A-Za-z_0-9.]+, ptr %cslot_[0-9]+/ {
      reg = $3; sub(/,$/, "", reg)
      slot = $5; sub(/,$/, "", slot)
      if (reg == "%arg0" || nulled[slot] != 1) bad++
      held[reg] = slot
      next
    }
    inf && /^  store ptr null, ptr %cslot_[0-9]+/ {
      slot = $5; sub(/,$/, "", slot)
      for (r in held) if (held[r] == slot) cleared[r] = 1
      reset++
      next
    }
    inf && /call void @jyt_llvm_release_value_ptr\(ptr %/ {
      tmp = $0; sub(/.*\(ptr /, "", tmp); sub(/\).*/, "", tmp)
      if (tmp == "%arg0") bad++
      if ((tmp in held) && cleared[tmp] != 1) bad++
      rel++
    }
    END { exit !(rel > 0 && reset > 0 && bad == 0) }
  ' "$2"
}

# Negative control: doctoring a tracked release to omit its preceding cslot null-reset must fail the audit.
sed 's/store ptr null, ptr %cslot_0, align 8//' "$OUT-step.ll" > "$OUT-step.doctored.ll"
if cslot_reset_audit '@hey_fn_u0_a0' "$OUT-step.doctored.ll"; then
  fail 'audit accepted a doctored step IR that omitted cslot null-reset before release'
fi
rm -f "$OUT-step.doctored.ll"

cslot_reset_audit '@hey_fn_u0_a0' "$OUT-step.ll" \
  || fail 'step function releases a body slot without clearing its cleanup slot or releases %arg0'

# -- 2. supervised path: the multi-message null-reset witness -----------------
./bin/jayotee build --keep-ir test/fixtures/compiler/actor_epilogue_release_loop.jyt -o "$OUT-loop" >/dev/null
loop_out="$("$OUT-loop")"
test -n "$loop_out" || fail 'loop fixture produced no output'
expected_loop='loaded 2
done load
done skip
loaded 2
done load
done skip'
test "$loop_out" = "$expected_loop" || fail "loop fixture output wrong: $loop_out"

cslot_reset_audit '@hey_fn_u0_a0' "$OUT-loop.ll" \
  || fail 'supervised actor releases a body slot without clearing its cleanup slot or releases %arg0'

# -- 3. bare `exit`: both supervised and pooled actors release before ret 0 ---
./bin/jayotee build --keep-ir test/fixtures/compiler/actor_epilogue_release_exit.jyt -o "$OUT-exit" >/dev/null
exit_out="$("$OUT-exit")"
test -n "$exit_out" || fail 'exit fixture produced no output'
expected_exit='once a
once b
pooled c'
test "$exit_out" = "$expected_exit" || fail "exit fixture output wrong: $exit_out"

for actor_fn in '@hey_fn_u0_a0' '@hey_fn_u0_a3'; do
  cslot_reset_audit "$actor_fn" "$OUT-exit.ll" \
    || fail "bare exit actor $actor_fn failed cleanup-slot reset audit"
  awk -v fn="$actor_fn" '
    index($0, "define i64 " fn "(ptr %arg0)") == 1 { inf = 1; next }
    inf && /^}/ { inf = 0 }
    inf && /^[A-Za-z_.0-9]+:$/ { rel = 0; popped = 0 }
    inf && /call void @jyt_llvm_release_value_ptr\(ptr %v/ { rel++ }
    inf && /call void @jyt_frame_cleanup_pop/ { if (rel > 0) popped = 1 }
    inf && /^  ret i64 0$/ && popped == 1 { ok = 1 }
    END { exit !(ok == 1) }
  ' "$OUT-exit.ll" || fail "bare exit path in $actor_fn did not release body locals before ret i64 0"
done

printf 'actor epilogue release regression ok\n'
