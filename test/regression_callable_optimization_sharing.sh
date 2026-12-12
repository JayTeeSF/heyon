#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/test/lib/a2a_symbol.sh"
mkdir -p build/callable-sharing

source=test/fixtures/compiler/callable_optimization_sharing.jyt
expected='13
26'

build/jyt-selfc --emit-hir "$source" -o build/callable-sharing/app.hir >/dev/null
build/jyt-selfc --emit-mir "$source" -o build/callable-sharing/app.mir >/dev/null
ruby -rjson -e '
  hir = JSON.parse(File.read("build/callable-sharing/app.hir"))
  mir = JSON.parse(File.read("build/callable-sharing/app.mir"))
  abort("bad hir format") unless hir["format"] == "hey-hir-artifact"
  abort("bad mir format") unless mir["format"] == "hey-mir-artifact"
  raw = File.read("build/callable-sharing/app.hir")
  %w[transform TransformWorker TransformActor].each do |name|
    abort("missing #{name} in HIR") unless raw.include?("\"#{name}\"")
  end
'

# stage0 lane retired: stage 0 deleted. The product lane (`hey build`) answers the pinned expected output;
# --keep-ir leaves app-llvm.ll and app.mir provides the canonical link plan symbol.
out="build/callable-sharing/app-llvm"
./bin/jayotee build --receipt --keep-ir "$source" -o "$out" >build/callable-sharing/build.log
[ "$($out)" = "$expected" ]

# Actors and workers add runtime envelopes but must not clone a separate transform implementation.
TRANSFORM_SYM="$(a2a_symbol_from_mir build/callable-sharing/app.mir transform)"
[ "$(grep -c "^define .*@$TRANSFORM_SYM(" build/callable-sharing/app-llvm.ll || true)" -le 1 ]

printf '%s\n' 'callable optimization sharing regression ok helper_body=single function=true worker=true actor=true llvm=true stage0=retired scheduling_overhead=separate'
