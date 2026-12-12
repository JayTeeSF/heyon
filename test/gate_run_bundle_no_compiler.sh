#!/bin/sh
# A production distribution of a Hey program is its native binary and nothing that can compile Hey:
#   1. `make dist-app RUN_APP=<built program>` stages the run bundle (tools/jyt_dist_stage.jyt --kind run);
#   2. the bundle holds bin/<app> and its status record only: no driver, pipeline, resolver, toolchain tool,
#      stdlib source or archive, runtime object or seed, and no developer interpreter (hey, SDK-only);
#   3. the program runs from a directory outside any checkout with an empty environment (no JYT_ROOT, no SDK);
#   4. the dynamic libraries it loads at startup are listed, and none lies in the checkout or an SDK.
# RED controls: a bundle with the toolchain tool, or with the interpreter front hey, is refused by check 2.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/hey-run-bundle.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p; s/^\(HTGZ_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
fail() { echo "run bundle: FAIL: $*" >&2; exit 1; }

printf 'program\n  says "bundled app"\nend\n' > "$WORK/app.jyt"
env JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
  HEY_SELFC_SEED_COMPILER="$ROOT/build/jyt-toolchain" HEY_SELFC_RESOLVER="$ROOT/build/jyt-resolve" \
  "$ROOT/build/jyt-selfc" "$WORK/app.jyt" -o "$WORK/app" > "$WORK/build.log" 2>&1 \
  || { cat "$WORK/build.log" >&2; fail 'the program did not build'; }
make -C "$ROOT" --no-print-directory dist-app RUN_APP="$WORK/app" RUN_APP_NAME=app RUN_BUNDLE_DIR="$WORK/bundle" > "$WORK/dist.log" 2>&1 \
  || { cat "$WORK/dist.log" >&2; fail 'make dist-app failed'; }

compiler_free() {
  bundle=$1
  found=$(cd "$bundle" && find . -type f | sort)
  for path in $found; do
    case "$path" in
      ./bin/app|./lib/hey/toolchain/STATUS.md) ;;
      *) echo "unexpected file in the run bundle: $path"; return 1 ;;
    esac
  done
  return 0
}
compiler_free "$WORK/bundle" || fail 'the run bundle carries more than the program'
grep -q '^recipient_compile=false$' "$WORK/bundle/lib/hey/toolchain/STATUS.md" || fail 'the bundle status does not record recipient_compile=false'

# RED control: a compiler executable in the bundle is refused.
cp -R "$WORK/bundle" "$WORK/red"
cp "$ROOT/build/jyt-toolchain" "$WORK/red/bin/hey-toolchain"
if compiler_free "$WORK/red" > /dev/null; then fail 'RED control: a bundle with the toolchain tool was accepted'; fi
rm -rf "$WORK/red"; cp -R "$WORK/bundle" "$WORK/red"
printf '#!/bin/sh\n' > "$WORK/red/bin/jayotee"; chmod +x "$WORK/red/bin/jayotee"
if compiler_free "$WORK/red" > /dev/null; then fail 'RED control: a bundle with the interpreter front hey was accepted'; fi

mkdir "$WORK/elsewhere"
cp "$WORK/bundle/bin/app" "$WORK/elsewhere/app"
out=$(cd "$WORK/elsewhere" && env -i PATH=/usr/bin:/bin HOME="$WORK/elsewhere" ./app) || fail 'the program did not run without an SDK'
[ "$out" = 'bundled app' ] || fail "the program printed: $out"

if command -v otool > /dev/null 2>&1; then libraries=$(otool -L "$WORK/elsewhere/app" | tail -n +2 | awk '{print $1}')
else libraries=$(ldd "$WORK/elsewhere/app" | awk '{print ($3 != "" ? $3 : $1)}'); fi
for library in $libraries; do
  case "$library" in
    "$ROOT"/*|*/libexec/hey/*|*/lib/hey/*) fail "the program loads $library from a checkout or an SDK" ;;
  esac
done
echo "run bundle: PASS: bin/app only, runs with an empty environment outside any checkout; startup libraries: $(echo $libraries | tr ' ' ',')"
