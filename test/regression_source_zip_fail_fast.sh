#!/usr/bin/env sh
set -u

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT" || exit 1

root="build/regression-source-zip-fail-fast"
repo="$root/repo"
archive="$ROOT/$root/incomplete.zip"
valid_archive="$ROOT/$root/valid.zip"
wrong_case_archive="$ROOT/$root/wrong-case.zip"
wrong_case_stage="$root/wrong-case-stage"
collision_archive="$ROOT/$root/collision.zip"
collision_stage="$root/collision-stage"
malformed_zip_fixture_strategy=central_directory

fail() {
  echo "source zip fail-fast regression failed: $*" >&2
  for diagnostic in \
    "$root/missing.out" \
    "$root/missing.err" \
    "$root/incomplete.out" \
    "$root/incomplete.err" \
    "$root/archive-builder.out" \
    "$root/archive-builder.err" \
    "$root/valid-builder.out" \
    "$root/valid-builder.err" \
    "$root/wrong-case-builder.out" \
    "$root/wrong-case-builder.err" \
    "$root/wrong-case-installer.out" \
    "$root/wrong-case-installer.err" \
    "$root/wrong-case-checker.out" \
    "$root/wrong-case-checker.err" \
    "$root/collision-builder.out" \
    "$root/collision-builder.err" \
    "$root/collision-installer.out" \
    "$root/collision-installer.err" \
    "$root/collision-checker.out" \
    "$root/collision-checker.err"
  do
    if [ -s "$diagnostic" ]; then
      echo "--- $diagnostic ---" >&2
      cat "$diagnostic" >&2
    fi
  done
  if [ -d "$repo/.git" ]; then
    echo "--- temporary repository status ---" >&2
    git -C "$repo" status --short >&2 || true
  fi
  exit 1
}

assert_repo_untouched() {
  [ "$(cat "$repo/Makefile")" = sentinel ] || fail "$1 changed Makefile"
  [ -f "$repo/runtime/keep.c" ] || fail "$1 removed tracked runtime file"
  [ -z "$(git -C "$repo" status --short)" ] || fail "$1 dirtied temporary checkout"
}

rm -rf "$root" || fail "could not reset $root"
mkdir -p "$repo/runtime" || fail "could not create temporary repository"
printf 'sentinel\n' > "$repo/Makefile" || fail "could not write Makefile sentinel"
printf 'runtime sentinel\n' > "$repo/runtime/keep.c" || fail "could not write runtime sentinel"

(
  cd "$repo" || exit 1
  git init -q || exit 1
  git config user.email test@example.invalid || exit 1
  git config user.name 'Hey test' || exit 1
  git config commit.gpgsign false || exit 1
  git config tag.gpgsign false || exit 1
  git config core.hooksPath /dev/null || exit 1
  git add Makefile runtime/keep.c || exit 1
  git commit --no-gpg-sign -qm baseline || exit 1
) || fail "could not create hermetic temporary Git baseline"

if ./libexec/jyt-apply-source-zip "$ROOT/$root/missing.zip" --repo "$repo" >"$root/missing.out" 2>"$root/missing.err"
then
  fail "missing archive unexpectedly succeeded"
fi
grep -F 'archive not found' "$root/missing.err" >/dev/null || fail "missing-archive diagnostic changed"
assert_repo_untouched "missing archive"

./bin/jayotee test/fixtures/source_apply/make_incomplete_archive.jyt "$archive" \
  >"$root/archive-builder.out" 2>"$root/archive-builder.err" || fail "could not create incomplete source archive fixture"

if ./libexec/jyt-apply-source-zip "$archive" --repo "$repo" >"$root/incomplete.out" 2>"$root/incomplete.err"
then
  fail "incomplete archive unexpectedly succeeded"
fi
grep -F 'archive is missing exact-case entry' "$root/incomplete.err" >/dev/null || fail "incomplete-archive structural diagnostic changed"
assert_repo_untouched "incomplete archive"

./bin/jayotee tools/jyt_source_archive.jyt "$valid_archive" \
  >"$root/valid-builder.out" 2>"$root/valid-builder.err" || fail "could not create valid source archive fixture"

command -v zip >/dev/null 2>&1 || fail "zip command is required for malformed ZIP fixtures"

rm -rf "$wrong_case_stage"
mkdir -p "$wrong_case_stage/stdlib" || fail "could not create wrong-case staging directory"
cp "$valid_archive" "$wrong_case_archive" || fail "could not copy valid archive for wrong-case fixture"
unzip -p "$valid_archive" stdlib/Text.jyt > "$wrong_case_stage/stdlib/text.jyt" || fail "could not stage wrong-case canonical module bytes"
zip -q -d "$wrong_case_archive" stdlib/Text.jyt \
  >"$root/wrong-case-builder.out" 2>"$root/wrong-case-builder.err" || fail "could not remove canonical entry from wrong-case archive fixture"
(
  cd "$wrong_case_stage" || exit 1
  zip -q -g "$wrong_case_archive" stdlib/text.jyt
) >>"$root/wrong-case-builder.out" 2>>"$root/wrong-case-builder.err" || fail "could not append wrong-case canonical module fixture"
unzip -Z1 "$wrong_case_archive" | grep -Fqx 'stdlib/text.jyt' || fail "wrong-case fixture is missing lowercase entry"
if unzip -Z1 "$wrong_case_archive" | grep -Fqx 'stdlib/Text.jyt'
then
  fail "wrong-case fixture retained canonical entry"
fi

if ./libexec/jyt-apply-source-zip "$wrong_case_archive" --repo "$repo" >"$root/wrong-case-installer.out" 2>"$root/wrong-case-installer.err"
then
  fail "wrong-case archive unexpectedly passed installer"
fi
grep -F 'archive is missing exact-case canonical module stdlib/Text.jyt' "$root/wrong-case-installer.err" >/dev/null || fail "installer did not identify wrong-case canonical module"
assert_repo_untouched "wrong-case archive"

if ./bin/jayotee tools/check_source_archive.jyt "$wrong_case_archive" "$root/wrong-case-validation" >"$root/wrong-case-checker.out" 2>"$root/wrong-case-checker.err"
then
  fail "wrong-case archive unexpectedly passed archive checker"
fi
grep -F 'source archive missing exact-case entry: stdlib/Text.jyt' "$root/wrong-case-checker.err" >/dev/null || fail "archive checker did not identify wrong-case canonical module"

rm -rf "$collision_stage"
mkdir -p "$collision_stage/stdlib" || fail "could not create collision staging directory"
cp "$valid_archive" "$collision_archive" || fail "could not copy valid archive for collision fixture"
unzip -p "$valid_archive" stdlib/Version.jyt > "$collision_stage/stdlib/version.jyt" || fail "could not stage case-collision alias bytes"
(
  cd "$collision_stage" || exit 1
  zip -q -g "$collision_archive" stdlib/version.jyt
) >"$root/collision-builder.out" 2>"$root/collision-builder.err" || fail "could not append case-collision alias fixture"
unzip -Z1 "$collision_archive" | grep -Fqx 'stdlib/Version.jyt' || fail "collision fixture is missing canonical entry"
unzip -Z1 "$collision_archive" | grep -Fqx 'stdlib/version.jyt' || fail "collision fixture is missing lowercase alias"

if ./libexec/jyt-apply-source-zip "$collision_archive" --repo "$repo" >"$root/collision-installer.out" 2>"$root/collision-installer.err"
then
  fail "case-colliding archive unexpectedly passed installer"
fi
grep -F 'archive contains case-colliding entries' "$root/collision-installer.err" >/dev/null || fail "installer did not identify case-colliding entries"
assert_repo_untouched "case-colliding archive"

if ./bin/jayotee tools/check_source_archive.jyt "$collision_archive" "$root/collision-validation" >"$root/collision-checker.out" 2>"$root/collision-checker.err"
then
  fail "case-colliding archive unexpectedly passed archive checker"
fi
grep -F 'source archive contains case-colliding entries' "$root/collision-checker.err" >/dev/null || fail "archive checker did not identify case-colliding entries"

echo 'source zip fail-fast regression ok missing_refused=true incomplete_refused=true wrong_case_refused=true collision_refused=true checkout_untouched=true exact_case_inventory=true canonical_module_ledger=true archive_checker=true checksum_required=false'
