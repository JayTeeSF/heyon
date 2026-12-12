#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM

cat > "$work/program.jyt" <<'HEY'
fn side_effect()
  says 'visible-output'
  return nil
end

program
  side_effect()
end
HEY

"$ROOT/bin/jayotee" "$work/program.jyt" > "$work/out" 2> "$work/err"
printf 'visible-output\n' > "$work/expected"
cmp "$work/expected" "$work/out"
test ! -s "$work/err"
if grep -Fqx 'nil' "$work/out"
then
  echo 'program mode leaked a REPL result' >&2
  exit 1
fi

printf 'program mode no-result-echo regression ok visible=true nil_echo=false\n'
