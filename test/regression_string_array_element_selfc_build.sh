#!/usr/bin/env sh
# A string-array element bound to a local and then measured/compared -- `let arg = args[i]`
# followed by `len(arg)` and `arg == "..."` -- must build on the DEFAULT (self-host) path and
# run correctly. This is the shape that broke build/jyt-selfc at 526a: the cross-function
# i64-element-array param read-win (hey_hir_i64_param_marks) was SOUND interpreted but
# MISCOMPILED at full module scale, so the compiled pipeline mis-typed the boxed element Int,
# `len(arg)` could not lower, and the build fell onto the legacy consumer and died (exit 70).
#
# This gate builds a real executable through the compiled pipeline and asserts: exit 0 and the right
# answer at runtime.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

work="build/string-array-element-selfc-build-gate"
rm -rf "$work"
mkdir -p "$work"

fix="$work/flagval.jyt"
cat > "$fix" <<'HEY'
import 'stdlib:Text'

private fn flag_value(args, name)
  let prefix = '--' + name + '='
  let i = 0
  while i < len(args)
    let arg = args[i]
    if arg == '-o'
      return 'dasho'
    end
    if Text.starts_with?(arg, prefix)
      return Text.slice(arg, len(prefix), len(arg) - len(prefix))
    end
    set i = i + 1
  end
  return 'none'
end
program
  says flag_value(['--out=hi', '-o'], 'out')
end
HEY

log="$work/build.log"
# Built by the product (`hey build`; formerly build/heyc build, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'string_array_element_selfc_build: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
if ! ./bin/jayotee build "$fix" -o "$work/flagval" > "$log" 2>&1; then
  echo "string-array-element gate: build FAILED (exit $?) -- the boxed element was mis-typed" >&2
  tail -8 "$log" >&2
  exit 1
fi

ans=$("$work/flagval" 2>>"$log")
[ "$ans" = "hi" ] || {
  echo "string-array-element gate: wrong runtime answer -- got '$ans', want 'hi'" >&2
  exit 1
}

printf 'string_array_element_selfc_build_ok=true run=%s\n' "$ans"
