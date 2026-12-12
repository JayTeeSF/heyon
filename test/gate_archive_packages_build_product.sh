#!/usr/bin/env sh
# Programs that call Archive.pack / Archive.extract and Packages.command BUILD AND RUN on the product route
# (`hey build`: HIR -> MIR -> JytLlvm). This is the behavioural cell of the deleted native-bridge parity gate,
# moved to the product: those runtime builtins once reached a customer as an undefined-symbol build failure.
#   1. archive: pack a scratch file, extract it, and the extracted bytes equal the original;
#   2. packages: Packages.command(['verify', the template package]) reports ok;
#   3. RED control: a wrong expected extracted payload fails the comparison, and a program calling a builtin
#      that does not exist (archive_pack_missing) does not build.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="${ARCHIVE_PACKAGES_WORK:-$ROOT/build/gate-archive-packages-build-product}"
rm -rf "$WORK"; mkdir -p "$WORK/src"
fail() { echo "gate_archive_packages_build_product: RED: $*" >&2; exit 1; }
printf 'archive payload %s\n' "$$" >"$WORK/src/a.txt"
cat >"$WORK/archive_call.jyt" <<HEY
import 'stdlib:Archive'

program
  let packed = Archive.pack('$WORK/src', ['a.txt'], '$WORK/bridge.zip')
  says packed['ok']
  let extracted = Archive.extract('$WORK/bridge.zip', '$WORK/out')
  says extracted['ok']
end
HEY
cat >"$WORK/packages_call.jyt" <<HEY
import 'stdlib:Packages'

program
  let outcome = Packages.command(['verify', '$ROOT/ecosystem/jyt_package_template'])
  says outcome['ok']
end
HEY
cat >"$WORK/missing_call.jyt" <<'HEY'
program
  says archive_pack_missing('a', ['b'], 'c')
end
HEY
for program in archive_call packages_call; do
  "$ROOT/bin/jayotee" build "$WORK/$program.jyt" -o "$WORK/$program" >"$WORK/$program.build.log" 2>&1 \
    || { tail -20 "$WORK/$program.build.log" >&2; fail "$program.jyt did not build on the product route"; }
  [ -x "$WORK/$program" ] || fail "$program.jyt reported success without an executable"
done
[ "$("$WORK/archive_call")" = "$(printf 'true\ntrue')" ] || fail 'Archive.pack/extract did not both report ok'
cmp -s "$WORK/src/a.txt" "$WORK/out/a.txt" || fail 'the extracted payload differs from the packed one'
[ "$(cd "$ROOT" && "$WORK/packages_call")" = 'true' ] || fail 'Packages.command verify did not report ok'
# RED controls.
printf 'not the payload\n' >"$WORK/wrong.txt"
if cmp -s "$WORK/wrong.txt" "$WORK/out/a.txt"; then fail 'the payload comparison cannot tell a wrong payload'; fi
if "$ROOT/bin/jayotee" build "$WORK/missing_call.jyt" -o "$WORK/missing_call" >"$WORK/missing_call.build.log" 2>&1; then
  fail 'a call to a builtin that does not exist built'
fi
[ ! -e "$WORK/missing_call" ] || fail 'a refused build published an executable'
echo 'gate_archive_packages_build_product: PASS'
