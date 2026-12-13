#!/usr/bin/env sh
# The product link dead-strips unreachable code (tools/jyt_toolchain_core.jyt tc_dead_strip). Decided from the
# linked executable's symbol table (nm), never from IR text:
#   1. a module with a called and an uncalled function: the called one is defined in the executable, the
#      uncalled one is not;
#   2. RED control: the same module with BOTH functions called defines both, so the nm check can see a
#      present symbol (case 1 then shows the unreached one removed, by MIR selection or the link);
#   3. both programs print their expected output.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="${DEAD_STRIP_WORK:-$ROOT/build/gate-product-dead-strip}"
rm -rf "$WORK"; mkdir -p "$WORK"
fail() { echo "gate_product_dead_strip: RED: $*" >&2; exit 1; }
cat >"$WORK/DeadStripProbe.jyt" <<'HEY'
import 'stdlib:Tls'

module DeadStripProbe
  fn deadstrip_kept_probe()
    return Tls.provider() != ''
  end

  fn deadstrip_unreached_probe()
    return Tls.provider_version() != ''
  end
end
HEY
cat >"$WORK/one.jyt" <<'HEY'
import './DeadStripProbe.jyt'

program
  says DeadStripProbe.deadstrip_kept_probe()
end
HEY
cat >"$WORK/both.jyt" <<'HEY'
import './DeadStripProbe.jyt'

program
  says DeadStripProbe.deadstrip_kept_probe()
  says DeadStripProbe.deadstrip_unreached_probe()
end
HEY
defines() { nm "$1" | awk -v want="$2" '($2 == "T" || $2 == "t") && index($3, want) > 0 { found = 1 } END { exit found ? 0 : 1 }'; }
defines_any() {
  bin="$1"; shift
  for sym in "$@"; do
    if defines "$bin" "$sym"; then return 0; fi
  done
  return 1
}
for program in one both; do
  "$ROOT/bin/jayotee" build "$WORK/$program.jyt" -o "$WORK/$program" >"$WORK/$program.build.log" 2>&1 \
    || { tail -20 "$WORK/$program.build.log" >&2; fail "$program.jyt did not build"; }
done
[ "$("$WORK/one")" = 'true' ] || fail 'one.jyt printed the wrong output'
[ "$("$WORK/both")" = "$(printf 'true\ntrue')" ] || fail 'both.jyt printed the wrong output'
defines_any "$WORK/both" jyt_llvm_tls_provider_value jyt_tls_provider_builtin || fail 'RED control: nm does not show the called symbol in both'
defines_any "$WORK/both" jyt_llvm_tls_provider_version_value jyt_tls_provider_version_builtin || fail 'RED control: nm does not show the second called symbol in both'
defines_any "$WORK/one" jyt_llvm_tls_provider_value jyt_tls_provider_builtin || fail 'the called symbol is missing from one'
if defines_any "$WORK/one" jyt_llvm_tls_provider_version_value jyt_tls_provider_version_builtin; then fail 'the uncalled function survived the product link'; fi
echo 'gate_product_dead_strip: PASS'
