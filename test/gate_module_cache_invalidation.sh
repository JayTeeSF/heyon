#!/usr/bin/env sh
# Negative-control & latency gate for M1 content-addressed .heymod module & prelude cache.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

mkdir -p "$ROOT/build/tmp"
WORK="$(mktemp -d "$ROOT/build/tmp/hey-heymod-gate.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

CACHE="$WORK/cache"
mkdir -p "$CACHE"

# 1. Hello world: cold miss -> warm hit + < 25ms resolver_unit_discovery + zero unused stdlib parsing.
cat > "$WORK/hello.hey" <<'EOF'
program
  says 'hello'
end
EOF

COLD_LOG="$WORK/cold.log"
WARM_LOG="$WORK/warm.log"

./libexec/hey-hermetic-run --private-cache "$CACHE" -- \
  env HEY_PHASE_PROFILE="$COLD_LOG" ./build/heyon build -o "$WORK/hello" "$WORK/hello.hey" >/dev/null
[ "$("$WORK/hello")" = "hello" ]
grep -q 'hey_phase=module_cache_miss' "$COLD_LOG"
ls "$CACHE/modules/"*.heymod >/dev/null 2>&1

rm -f "$WORK/hello" "$WORK/hello.build-cache.json"
./libexec/hey-hermetic-run --private-cache "$CACHE" -- \
  env HEY_PHASE_PROFILE="$WARM_LOG" ./build/heyon build -o "$WORK/hello" "$WORK/hello.hey" >/dev/null
[ "$("$WORK/hello")" = "hello" ]
grep -q 'hey_phase=module_cache_hit' "$WARM_LOG"
if grep -q 'stdlib/Jobs.hey' "$WARM_LOG"; then
  echo "FAIL: warm hello.hey should not lex/parse unused stdlib/Jobs.hey" >&2
  exit 1
fi
if grep -q 'stdlib/Json.hey' "$WARM_LOG"; then
  echo "FAIL: warm hello.hey should not lex/parse unused stdlib/Json.hey" >&2
  exit 1
fi

WARM_MS="$(awk '/hey_phase=resolver_unit_discovery event=done/ { for (i=1;i<=NF;i++) if ($i ~ /^ms=/) { sub(/^ms=/, "", $i); print $i; exit } }' "$WARM_LOG")"
echo "m1_warm_resolver_unit_discovery_ms=${WARM_MS}"
if [ -z "$WARM_MS" ] || [ "$WARM_MS" -ge 25 ]; then
  echo "FAIL: warm resolver_unit_discovery=${WARM_MS}ms >= 25ms target" >&2
  exit 1
fi

# 2. Negative control 1: editing an imported user module invalidates its .heymod entry & updates output.
cat > "$WORK/dep.hey" <<'EOF'
module Dep
  fn value()
    return 'v1'
  end
end
EOF
cat > "$WORK/main.hey" <<'EOF'
import './dep.hey'
program
  says Dep.value()
end
EOF

DEP_LOG1="$WORK/dep1.log"
DEP_LOG2="$WORK/dep2.log"
./libexec/hey-hermetic-run --private-cache "$CACHE" -- \
  env HEY_PHASE_PROFILE="$DEP_LOG1" ./build/heyon build -o "$WORK/app" "$WORK/main.hey" >/dev/null
[ "$("$WORK/app")" = "v1" ]
grep -q 'hey_phase=module_cache_miss.*dep.hey' "$DEP_LOG1"

cat > "$WORK/dep.hey" <<'EOF'
module Dep
  fn value()
    return 'v2-edited'
  end
end
EOF
rm -f "$WORK/app" "$WORK/app.build-cache.json"
./libexec/hey-hermetic-run --private-cache "$CACHE" -- \
  env HEY_PHASE_PROFILE="$DEP_LOG2" ./build/heyon build -o "$WORK/app" "$WORK/main.hey" >/dev/null
[ "$("$WORK/app")" = "v2-edited" ]
grep -q 'hey_phase=module_cache_miss.*dep.hey' "$DEP_LOG2"

# 3. Negative control 2: editing a stdlib dependency invalidates the prelude bundle .heymod.
STDLIB_COPY="$WORK/stdlib_copy"
cp -R "$ROOT/stdlib" "$STDLIB_COPY"
STD_CACHE="$WORK/std_cache"
mkdir -p "$STD_CACHE"
cat > "$WORK/use_text.hey" <<'EOF'
import 'stdlib:Text'
program
  says Text.trim('  ok  ')
end
EOF

STD_LOG1="$WORK/std1.log"
STD_LOG2="$WORK/std2.log"
./libexec/hey-hermetic-run --private-cache "$STD_CACHE" -- \
  env HEY_STDLIB_PATH="$STDLIB_COPY" HEY_PHASE_PROFILE="$STD_LOG1" ./build/hey-selfc-pipeline-product compile-llvm "$WORK/use_text.hey" "$WORK/use_text.ll" >/dev/null
BUNDLE_BEFORE="$(ls "$STD_CACHE/modules/"prelude_[0-9a-f]*.heymod | sort)"

printf '\n# negative-control edit\n' >> "$STDLIB_COPY/Text.hey"
rm -f "$WORK/use_text.ll"
./libexec/hey-hermetic-run --private-cache "$STD_CACHE" -- \
  env HEY_STDLIB_PATH="$STDLIB_COPY" HEY_PHASE_PROFILE="$STD_LOG2" ./build/hey-selfc-pipeline-product compile-llvm "$WORK/use_text.hey" "$WORK/use_text.ll" >/dev/null
grep -q 'hey_phase=module_cache_miss.*prelude-bundle' "$STD_LOG2"
BUNDLE_AFTER="$(ls "$STD_CACHE/modules/"prelude_[0-9a-f]*.heymod | sort)"
if [ "$BUNDLE_BEFORE" = "$BUNDLE_AFTER" ]; then
  echo "FAIL: editing stdlib/Text.hey did not generate a new content-addressed prelude bundle" >&2
  exit 1
fi

# 4. Negative control 3: changing compiler_abi_id invalidates the cache.
ABI_LOG="$WORK/abi.log"
rm -f "$WORK/hello" "$WORK/hello.build-cache.json"
./libexec/hey-hermetic-run --private-cache "$CACHE" -- \
  env HEY_MODULE_CACHE_ABI_SALT="abi-neg-control-v2" HEY_PHASE_PROFILE="$ABI_LOG" ./build/heyon build -o "$WORK/hello" "$WORK/hello.hey" >/dev/null
[ "$("$WORK/hello")" = "hello" ]
grep -q 'hey_phase=module_cache_miss.*prelude-bundle' "$ABI_LOG"

echo "PASS: gate_module_cache_invalidation (warm=${WARM_MS}ms, all 3 negative controls verified)"
