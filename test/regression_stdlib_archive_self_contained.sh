#!/usr/bin/env sh
# A compiled stdlib call must be carried by the application/archive. Running
# from outside the checkout with an empty environment must not need a compiler
# process, resolver, or runtime sidecar.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. ./libexec/htgz-env.sh >/dev/null

OUT="$(mktemp -d "${TMPDIR:-/tmp}/hey-stdlib-self-contained.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT INT TERM
cat > "$OUT/canary.jyt" <<'HEY'
import 'stdlib:Text'
program
  says 'CANARY:' + Text.pad_left('7', 3, '0')
end
HEY

# Built by the product (`hey build`; formerly heyc build, stage 0 deleted). RED: an output other than CANARY:007.
[ -x build/jyt-selfc ] || { echo 'stdlib_archive_self_contained: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build "$OUT/canary.jyt" -o "$OUT/canary" >"$OUT/build.log" 2>&1 || {
  cat "$OUT/build.log" >&2
  echo 'stdlib archive canary did not compile through the Hey LLVM pipeline' >&2
  exit 1
}

( cd "$OUT" && env -i "$OUT/canary" ) > "$OUT/output"
grep -Fx 'CANARY:007' "$OUT/output" >/dev/null || {
  cat "$OUT/output" >&2
  echo 'compiled stdlib call failed without checkout/toolchain environment' >&2
  exit 1
}
printf 'stdlib_archive_self_contained=PASS runtime_toolchain_dependency=absent output=CANARY:007\n'
