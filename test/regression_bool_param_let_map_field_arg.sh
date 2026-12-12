#!/usr/bin/env sh
# A boolean bound from a bool PARAM (`let cur = seen`), returned inside a map literal
# (`return {seen: cur, ok: ok}`), then read back and THREADED as a bool argument to another
# function, must survive the product compiler (`hey build`). Historically this was the exact defect that miscompiled
# STAGE-B's call-site proof (hey_hir_validate_calls returns {seen, ok}; hey_hir_scan_body_calls
# reads r.seen/r.ok and passes them as bool args): the emitter classified `let cur = seen` as a
# STRING local (heyc_llvm_is_string_expr claims booleans), so the map literal stored the field with
# json_put_key_cstr_owned -- the string "true" -- and value_to_i64("true") coerced to 0 when the
# field was passed as a bool arg. The read-win then wrongly accepted a string-array call site and
# build/jyt-selfc mis-typed a boxed element Int. Fix: `let x = <bool>` must be a bool local, not a
# string local (then in the stage-0 runtime/heyc.c, the `is_string_expr && !is_bool_expr` guards; stage 0 is deleted).
# RED: the pinned answer `true`; a missing product compiler fails, never skips.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

work="build/bool-param-let-map-field-arg-gate"
rm -rf "$work"
mkdir -p "$work"

fix="$work/boolmap.jyt"
cat > "$fix" <<'HEY'
fn vc(seen, ok)
  let cur_seen = seen
  let cur_ok = ok
  return {seen: cur_seen, ok: cur_ok}
end
fn scan(seen, ok)
  return {seen: seen, ok: ok}
end
program
  let r = vc(true, false)
  let out = scan(r.seen, r.ok)
  says to_s(out.seen)
end
HEY

log="$work/build.log"
[ -x "$ROOT/build/jyt-selfc" ] || { echo "bool-param-let-map gate: build/jyt-selfc is missing; run make build/jyt-selfc" >&2; exit 1; }
if ! ./bin/jayotee build --keep-ir "$fix" -o "$work/boolmap" > "$log" 2>&1; then
  echo "bool-param-let-map gate: build FAILED (exit $?)" >&2
  tail -8 "$log" >&2
  exit 1
fi

# The map field must be stored as a bool, not the string "true".
owned=$(ruby test/support/llvm_facts.rb calls "$work/boolmap.ll" hey_llvm_json_put_key_cstr_owned)
if [ "$owned" -gt 0 ]; then
  echo "bool-param-let-map gate: a bool map field was stored via json_put_key_cstr_owned (string) -- let-from-bool-param mis-typed as string" >&2
  echo "bool-param-let-map gate: $owned call(s) to hey_llvm_json_put_key_cstr_owned in the emitted module" >&2
  exit 1
fi

ans=$("$work/boolmap" 2>>"$log")
[ "$ans" = "true" ] || {
  echo "bool-param-let-map gate: wrong runtime answer -- got '$ans', want 'true' (boxed bool threaded as bool arg coerced to 0)" >&2
  exit 1
}

printf 'bool_param_let_map_field_arg_ok=true run=%s\n' "$ans"
