#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/bin/lib/jyt-version-lib"
VERSION="$(hey_version_current "$ROOT")"
step() { printf '\n== release-b: %s ==\n' "$*"; }

if [ -n "${JYT_DIST_DIR:-}" ]; then
  DIST_DIR="$JYT_DIST_DIR"
else
  step "build host dist"
  make -j "${JYT_RELEASE_JOBS:-2}" dist-host >/dev/null
  DIST_DIR="$(find dist -maxdepth 1 -type d -name "hey-${VERSION}-*" | head -1)"
fi

[ -n "$DIST_DIR" ] || { echo "release_b_dist_verify: dist not found for $VERSION" >&2; exit 1; }
for path in \
  "$DIST_DIR/bin/jayotee" \
  "$DIST_DIR/bin/jayotee-selfc" \
  "$DIST_DIR/bin/jayotee-package" \
  "$DIST_DIR/libexec/hey/hey-toolchain" \
  "$DIST_DIR/libexec/hey/hey-resolve"
do
  [ -x "$path" ] || { echo "release_b_dist_verify: missing executable $path" >&2; exit 1; }
done
[ ! -e "$DIST_DIR/bin/heyc" ] || { echo "release_b_dist_verify: public bin/heyc must remain absent" >&2; exit 1; }
[ ! -e "$DIST_DIR/bin/hirb" ] || { echo "release_b_dist_verify: public bin/hirb must remain absent" >&2; exit 1; }

expect_version() {
  label=$1
  path=$2
  actual="$("$path" --version 2>&1)" || {
    status=$?
    echo "release_b_dist_verify: $label --version failed status=$status: $actual" >&2
    exit "$status"
  }
  [ "$actual" = "$VERSION" ] || {
    echo "release_b_dist_verify: $label version mismatch expected=$VERSION actual=$actual" >&2
    exit 1
  }
}
expect_status_marker() {
  marker=$1
  status_path="$DIST_DIR/lib/hey/toolchain/STATUS.md"
  grep -F "$marker" "$status_path" >/dev/null || {
    echo "release_b_dist_verify: STATUS.md missing marker: $marker" >&2
    cat "$status_path" >&2
    exit 1
  }
}

step "public binaries and internal bootstrap"
expect_version hey "$DIST_DIR/bin/jayotee"
expect_version hey-selfc "$DIST_DIR/bin/jayotee-selfc"
expect_version hey-package "$DIST_DIR/bin/jayotee-package"
expect_version hey-toolchain "$DIST_DIR/libexec/hey/hey-toolchain"
expect_status_marker 'Public compiler/package binaries: compiled from .jyt sources.'
expect_status_marker 'Native toolchain tool (link, target profile): libexec/hey/hey-toolchain.'
expect_status_marker 'Self-hosted program resolver: libexec/hey/hey-resolve.'

step "distribution shebang execution"
rm -rf build/release-b-dist
mkdir -p build/release-b-dist
PATH="$ROOT/$DIST_DIR/bin:$PATH" \
JYT_ROOT="$ROOT/$DIST_DIR" \
JYT_STDLIB_PATH="$ROOT/$DIST_DIR/stdlib" \
JYT_RUN_CACHE_DIR="$ROOT/build/release-b-dist/run-cache" \
JYT_COMPILER_BUILD_DIR="$ROOT/build/release-b-dist/compiler-cache" \
"$DIST_DIR/specs/conformance/core/090_shebang_script_args.jyt" DistAda \
  | grep -x 'script:DistAda' >/dev/null

# The native-c host was the stage-0 compiled pipeline (hey-selfc maps native-c to stage0); stage0 lane retired: stage 0
# deleted. The llvm host stays and answers the expected output; RED: a planted wrong greeting must not match.
step "the product Hey compiler host"
for host in llvm
do
  JYT_ROOT="$ROOT/$DIST_DIR" \
  JYT_STDLIB_PATH="$ROOT/$DIST_DIR/stdlib" \
  JYT_COMPILER_BUILD_DIR="$ROOT/build/release-b-dist/compiler-cache" \
  "$DIST_DIR/bin/jayotee-selfc" \
    --emit-mir "$ROOT/$DIST_DIR/examples/hello.jyt" \
    -o "$ROOT/build/release-b-dist/hello-$host.mir" >/dev/null

  JYT_ROOT="$ROOT/$DIST_DIR" \
  JYT_STDLIB_PATH="$ROOT/$DIST_DIR/stdlib" \
  JYT_COMPILER_BUILD_DIR="$ROOT/build/release-b-dist/compiler-cache" \
  "$DIST_DIR/bin/jayotee-selfc" \
    "$ROOT/$DIST_DIR/examples/hello.jyt" \
    -o "$ROOT/build/release-b-dist/hello-$host" >/dev/null

  "$ROOT/build/release-b-dist/hello-$host" > "$ROOT/build/release-b-dist/hello-$host.out"
  grep -x 'Hello, world' "$ROOT/build/release-b-dist/hello-$host.out" >/dev/null
done
if grep -x 'Hello, planted' "$ROOT/build/release-b-dist/hello-llvm.out" >/dev/null; then
  echo "release_b_dist_verify: RED control matched a planted wrong greeting" >&2; exit 1
fi

step "product selfc forwarding"
JYT_ROOT="$ROOT/$DIST_DIR" \
JYT_STDLIB_PATH="$ROOT/$DIST_DIR/stdlib" \
JYT_COMPILER_BUILD_DIR="$ROOT/build/release-b-dist/compiler-cache" \
"$DIST_DIR/bin/jayotee" selfc \
  --emit-mir "$ROOT/$DIST_DIR/examples/hello.jyt" \
  -o "$ROOT/build/release-b-dist/hello-forwarded.mir" >/dev/null
cmp build/release-b-dist/hello-llvm.mir build/release-b-dist/hello-forwarded.mir
[ ! -e "$DIST_DIR/build" ] || { echo "release_b_dist_verify: verification polluted distribution with build cache" >&2; exit 1; }

printf 'release_b_dist_verify ok version=%s public_binaries=3 compiler_hosts=1\n' "$VERSION"
