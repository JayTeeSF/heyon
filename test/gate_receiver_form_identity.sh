#!/bin/sh
# Receiver-form calls publish a RESOLVED IDENTITY, selected LEXICALLY.
#
#   imported selector -> resolver-selected provider -> resolved symbol identity
#     -> authorized form -> receiver-is-arg0 -> published call row
#
# Dotted selection is LEXICAL, never type-directed: the member is a selector resolved through the same
# imported-symbol table the bare form uses, so the receiver's TYPE never chooses among providers. The
# permanent control is the mirror falsifier -- one spelling, different adopted providers, distinct
# identities that MUST NOT collapse.
set -e
cd "$(dirname "$0")/.."
. ./libexec/jyt-hermetic-env.sh

WORK="${TMPDIR:-/tmp}/receiver-form-$$"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT

echo "provenance resolver_source=$JYT_STDLIB_PATH/JytNames.jyt"
echo "provenance resolver_hash=$(shasum -a 256 stdlib/JytNames.jyt | cut -d' ' -f1)"
echo "provenance artifact_source=$JYT_STDLIB_PATH/JytProgramResolution.jyt"
echo "provenance artifact_hash=$(shasum -a 256 stdlib/JytProgramResolution.jyt | cut -d' ' -f1)"

fail() { echo "RED: $1" >&2; exit 1; }
resolve() {
  hey_hermetic_exec ./build/jayotee tools/jyt_resolve_program.jyt \
    "test/fixtures/resolution/$1.jyt" "$WORK/$1.res" >"$WORK/$1.log" 2>&1 \
    || { cat "$WORK/$1.log" >&2; fail "resolve failed for $1"; }
}
# Call rows for the fixture's OWN unit only; provider units are not under test.
own_rows() { awk -F'\t' '$1=="call" && $2=="0"' "$WORK/$1.res"; }
field() { awk -F'\t' -v f="$2" -v form="$3" '$1=="call" && $2=="0" && $15==form {print $f}' "$WORK/$1.res"; }

resolve receiver_form_adopted
resolve receiver_form_unadopted
resolve receiver_form_other_provider

# C1 an ADOPTED receiver exposure publishes a resolved identity, with the receiver as argument 0.
[ -n "$(field receiver_form_adopted 9 receiver)" ] \
  || fail 'C1 an adopted receiver exposure published NO resolved identity'
[ "$(field receiver_form_adopted 9 receiver)" = "AVLTree" ] \
  || fail 'C1 receiver call resolved to the wrong provider'
[ "$(field receiver_form_adopted 16 receiver)" = "0" ] \
  || fail 'C1 receiver_argument is not 0 -- the receiver is argument 0 of the resolved operation'

# C2 ONE IDENTITY, TWO SPELLINGS. AVLTree is UNMIGRATED, so both spellings reach it through the
# compatibility projection and must still name the SAME (target_unit, target_function). If these
# ever differ, spelling has become identity again. Form ENFORCEMENT is proved separately, against a
# migrated exposure, in gate_exposure_migration_stages.sh.
bare_id="$(field receiver_form_adopted 13 bare).$(field receiver_form_adopted 14 bare)"
recv_id="$(field receiver_form_adopted 13 receiver).$(field receiver_form_adopted 14 receiver)"
[ "$bare_id" = "$recv_id" ] \
  || fail "C2 bare form resolved to $bare_id but receiver form to $recv_id -- one operation, two identities"

# C3 an unadopted selector falls through to the explicitly dotted DEFAULT OUTER exposure.
# It does not acquire AVLTree identity from the receiver's runtime type.
[ "$(field receiver_form_unadopted 9 receiver)" = "BuiltIns" ] \
  || fail 'C3 the unadopted receiver did not resolve to the default outer exposure'
[ "$(field receiver_form_unadopted 13 receiver).$(field receiver_form_unadopted 14 receiver)" = "-1.-1" ] \
  || fail 'C3 BuiltIns was fabricated as a compiled function target'
[ "$(field receiver_form_unadopted 17 receiver)" = "1" ] \
  || fail 'C3 the BuiltIns receiver call carries no MAP_PUT operation id'

# C4 ★ THE MIRROR FALSIFIER ★ same spelling, different adopted provider, DISTINCT identities.
other_provider="$(field receiver_form_other_provider 9 receiver)"
other_id="$(field receiver_form_other_provider 13 receiver).$(field receiver_form_other_provider 14 receiver)"
[ "$other_provider" = "Dictionary" ] \
  || fail 'C4 the other provider did not resolve to Dictionary'
[ "$other_id" != "$recv_id" ] \
  || fail "C4 IDENTITIES COLLAPSED: AVLTree.put and Dictionary.put both resolved to $recv_id"

# C5 was REMOVED ON PURPOSE. It asserted that a same-scope selector collision refuses both
# selectors -- which is TODAY'S BEHAVIOUR, not the settled rule. The settled rule is that the
# later selector wins with a warning. A mechanism gate that pins a defect turns the defect into a
# specification, so that expectation lives where it can stay visible AS A BUG:
#     test/known_red/module_conformance_selector_semantics_contract.sh
#         MODULE-CONFORMANCE-OVERRIDE   later selector must win, with a warning
#         MODULE-CONFORMANCE-NAMESPACE  `import M exposing: f` must not destroy M.f(...)
# This gate proves only the mechanism it owns: that an adopted receiver exposure publishes a
# resolved identity, and that distinct providers do not collapse.

# C6 every published call row states its form; an empty form cell means a phase forgot to declare one.
if awk -F'\t' '$1=="call" && ($15=="" || $15=="nil")' "$WORK/receiver_form_adopted.res" | grep -q .; then
  fail 'C6 a call row published an empty form cell'
fi

echo 'receiver_form_identity=ok cells=5/5'
