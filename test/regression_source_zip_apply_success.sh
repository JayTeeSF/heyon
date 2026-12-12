#!/usr/bin/env sh
set -eu
cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

if [ "$#" -ne 1 ]; then
  echo 'usage: regression_source_zip_apply_success.sh ARCHIVE.zip' >&2
  exit 64
fi
case "$1" in
  /*) archive=$1 ;;
  *) archive="$PWD/$1" ;;
esac

root=build/regression-source-zip-apply-success
repo="$root/repo"
installer="$root/installer"
rm -rf "$root"
mkdir -p "$repo/docs"
printf 'old makefile\n' > "$repo/Makefile"
printf 'obsolete\n' > "$repo/docs/obsolete-release-note.md"
(
  cd "$repo"
  git init -q
  git config user.email test@example.invalid
  git config user.name 'Hey test'
  git add Makefile docs/obsolete-release-note.md
  git commit -qm baseline
)

unzip -p "$archive" libexec/jyt-apply-source-zip > "$installer"
chmod +x "$installer"
"$installer" "$archive" --repo "$repo" > "$root/apply.out"

grep 'hey source apply ok mode=upgrade' "$root/apply.out" >/dev/null
test ! -e "$repo/docs/obsolete-release-note.md"
test -f "$repo/Makefile"
test ! -e "$repo/bin/hirb"
test -f "$repo/tools/jyt_repl.jyt"
test -x "$repo/libexec/jyt-apply-source-zip"
test -f "$repo/runtime/jyt_runtime_bundle.c"
test -f "$repo/learning/portal/index.html"
expected_version=$(./bin/subcmds/jayotee-version current)
grep "return '$expected_version'" "$repo/stdlib/Version.jyt" >/dev/null

printf 'source zip apply regression ok staged=true obsolete_removed=true complete_tree=true version=%s\n' "$expected_version"
