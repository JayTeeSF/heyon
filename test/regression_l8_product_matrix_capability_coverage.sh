#!/usr/bin/env sh
# Audits WHAT the product-matrix rows exercise (five language capabilities), not their registration shape; the expected y/n table below is a dated human audit, so a mismatch must be re-examined rather than silently pass, and the registry is read-only here.

set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

REGISTRY=tools/product_matrix/registry.tsv
test -f "$REGISTRY" || { echo "missing $REGISTRY" >&2; exit 1; }

bad=0
# Counted, never hardcoded, so the reported figure cannot drift from what the gate actually did.
PINNED=0
SOURCES_CHECKED=0
note() { printf '%s\n' "$*"; }
fail() { printf 'FAIL: %s\n' "$*" >&2; bad=1; }

# Confirm every row id this audit depends on is still registered, so a renamed/removed row is caught as drift instead of silently skipping.
TAB=$(printf '\t')
for id in cli-hello-run cli-repl-eval cli-spec-selftest \
          web-browser-runtime-parity web-dispatch-routes \
          web-learning-portal-build web-learning-portal-verify \
          ios-structural-sdk ios-native-app-simulator ios-device-app \
          android-structural-sdk android-native-project android-apk-build \
          appletv-prohibited-apis appletv-package-boundary \
          cli-actor-messaging ios-actor-native-app android-actor-native-project \
          appletv-actor-tv-app appletv-structural-canary \
          web-llvm-serve-record-hir cli-typed-json-bool-array-llvm; do
  PINNED=$(( PINNED + 1 ))
  grep -q "^${id}${TAB}" "$REGISTRY" || fail "registry no longer has row: $id"
done

# Content markers are deliberately simple textual greps: this gate audits which concepts a source touches, not whether the feature works.
has_actor()     { grep -Eq '(^|[^A-Za-z_])(actor |spawn |receive |send [A-Za-z_])' "$1" 2>/dev/null; }
# Either bracket is real evidence here: Hey blocks use do/end, never braces, so '[' and '{' can only be array or map literals.
has_immutable() { grep -Eq '(\[|\{|\.\.\.[A-Za-z_])' "$1" 2>/dev/null; }
# Narrower than has_immutable on purpose: an explicit JSON encode/decode call, not merely a structured record literal.
has_json()      { grep -Eq '(Json\.|\.to_json|from_json)' "$1" 2>/dev/null; }
has_module()    { grep -Eq "(^|[^A-Za-z_])(fn |module |import ')" "$1" 2>/dev/null; }

check() {
  # $1=id $2=source-file $3..$6 = expected y/n for actor,immutable,json,module
  id=$1; src=$2; exp_actor=$3; exp_imm=$4; exp_json=$5; exp_mod=$6
  SOURCES_CHECKED=$(( SOURCES_CHECKED + 1 ))
  if [ ! -f "$src" ]; then
    fail "$id: expected source $src is missing"
    return
  fi
  got_actor=n; has_actor "$src" && got_actor=y || true
  got_imm=n;   has_immutable "$src" && got_imm=y || true
  got_json=n;  has_json "$src" && got_json=y || true
  got_mod=n;   has_module "$src" && got_mod=y || true
  line="$id src=$src actor=$got_actor/$exp_actor immutable=$got_imm/$exp_imm json=$got_json/$exp_json module=$got_mod/$exp_mod"
  note "$line"
  [ "$got_actor" = "$exp_actor" ] || fail "$id: actor marker mismatch (got=$got_actor expected=$exp_actor) in $src"
  [ "$got_imm" = "$exp_imm" ]     || fail "$id: immutable-literal marker mismatch (got=$got_imm expected=$exp_imm) in $src"
  [ "$got_json" = "$exp_json" ]   || fail "$id: json marker mismatch (got=$got_json expected=$exp_json) in $src"
  [ "$got_mod" = "$exp_mod" ]     || fail "$id: module marker mismatch (got=$got_mod expected=$exp_mod) in $src"
}

note '== CLI =='
check cli-hello-run       examples/hello.hey         n n n n
check cli-spec-selftest   examples/tour_08_web.hey   n y n y

note '== Web =='
check web-browser-runtime-parity examples/tour_01_values.hey n y y n
check web-dispatch-routes       examples/tour_08_web.hey    n y n y
check web-learning-portal-build tools/hey_learning_portal.hey n y y y

note '== iOS / Android native-build source (both stage on examples/hello.hey) =='
check ios-native-app-simulator     examples/hello.hey n n n n
check android-native-project       examples/hello.hey n n n n
check ios-structural-sdk           tools/hey_ios_sdk_stage.hey     n y y y
check android-structural-sdk       tools/hey_android_sdk_stage.hey n y y y

# Registration is not measurement: these checks assert the SOURCES the actor rows name really carry actor messaging, since a row pointing at an actor-free source would close the gap on paper only.
note '== Actor-messaging rows added 2026-08-07 (sources must really use actors) =='
check cli-actor-messaging           examples/tour_03_actors.hey                 y n n n
check ios-actor-native-app          examples/mobile/native_ios_actor_app.hey     y y n y
check android-actor-native-project  examples/mobile/native_android_actor_app.hey y y n y
# The AppleTV actor row reuses the iOS actor source through the locked hey_ios_tv package, so it is checked by the line immediately above.

note '== Web: the only registered actor-messaging proof =='
if ! grep -q 'actor Counter' examples/tour_03_actors.hey 2>/dev/null; then
  fail "examples/tour_03_actors.hey no longer defines an actor -- web-browser-runtime-parity's actor claim is unbacked"
fi
if ! grep -q 'actors=true' test/browser_learning_runtime_test.js 2>/dev/null; then
  fail "test/browser_learning_runtime_test.js no longer asserts actors=true"
fi
if ! grep -q "tour_03" test/browser_learning_runtime_test.js 2>/dev/null; then
  : # tour files are discovered by numeric prefix, not by literal name; the
    # readdirSync/startsWith(prefix) scan is checked structurally instead.
fi
if ! grep -q "readdirSync" test/browser_learning_runtime_test.js 2>/dev/null; then
  fail "test/browser_learning_runtime_test.js no longer discovers tour_NN examples dynamically"
fi

# Negative findings the audit depends on: if one starts matching, the claimed gap is closed and this script is stale, so it must fail rather than keep claiming the gap.
note '== CLI: the three ORIGINAL cli rows still carry no actor messaging (their gap is closed by cli-actor-messaging, not by them changing) =='
for id in cli-hello-run cli-repl-eval cli-spec-selftest; do
  src=''
  case "$id" in
    cli-hello-run) src=examples/hello.hey ;;
    cli-spec-selftest) src=examples/tour_08_web.hey ;;
  esac
  if [ -n "$src" ] && has_actor "$src"; then
    fail "$id: $src now contains actor markers -- CLI actor-messaging gap may be closed; update the audit"
  fi
done

note '== iOS/Android: native-build source is still the trivial hello-world (expected gap) =='
for src in examples/hello.hey; do
  if has_actor "$src" || has_json "$src" || has_module "$src"; then
    fail "$src grew actor/json/module content -- the mobile native-build capability gap may be closed; update the audit"
  fi
done

# These two were GAP checks and are now COVERAGE checks with the polarity REVERSED: they fail if the registry reference is ever removed again.
note '== Compiler-defect coverage: web_llvm_serve_record unknown-field-ID =='
if grep -q 'llvm_web_serve_record' "$REGISTRY" 2>/dev/null; then
  note "covered: a registry row exercises test/fixtures/compiler/llvm_web_serve_record.hey. web-dispatch-routes and cli-spec-selftest still use the DIFFERENT, unaffected examples/tour_08_web.hey fixture, which is why a dedicated row was needed."
else
  fail "no registry row exercises test/fixtures/compiler/llvm_web_serve_record.hey any more -- the authoritative-HIR read of the web serve-record fixture is unwatched by the product matrix again."
fi

note '== Compiler-defect coverage: LLVM-direct typed-JSON boolean array round-trip =='
if grep -q "test/gate_differential_corpus.sh" "$REGISTRY" 2>/dev/null && [ -x test/regression_typed_boolean_serialization.sh ]; then
  note "covered: a registry row invokes test/gate_differential_corpus.sh and test/regression_typed_boolean_serialization.sh guards typed-JSON boolean round-trip in the interpreter and compiled lanes."
else
  fail "no registry row invokes test/gate_differential_corpus.sh alongside test/regression_typed_boolean_serialization.sh -- the typed-JSON boolean array round-trip is unwatched again."
fi

if [ "$bad" -eq 0 ]; then
  # actor_proof and actor_rows_registered stay separate fields on purpose: a registered row is not a receipt, and only cli+web are executable without a build slot.
  printf "l8 product matrix capability coverage audit ok registry_rows_pinned=$PINNED sources_checked=$SOURCES_CHECKED actor_proof=cli+web-measured actor_rows_registered=cli,web,ios,android,appletv actor_rows_registered_not_measured=ios,android,appletv json_proof=partial module_proof=partial native_build_proof=trivial-only-for-the-hello-world-rows web_llvm_serve_record_covered=true typed_json_bool_array_llvm_covered=registered-build-required\n"
  exit 0
else
  echo 'l8 product matrix capability coverage audit FAILED -- see FAIL lines above' >&2
  exit 1
fi
