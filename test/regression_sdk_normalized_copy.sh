#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

source="$tmp/source"
destination="$tmp/destination"
mkdir -p "$source/lib/clang/21/include" "$source/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby"
printf 'resource\n' > "$source/lib/clang/21/include/stddef.h"
printf 'ruby-header\n' > "$source/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby.h"
ln -s 21 "$source/lib/clang/21.0.0"
ln -s 2.6 "$source/System/Library/Frameworks/Ruby.framework/Versions/Current"
ln -s Versions/Current/Headers "$source/System/Library/Frameworks/Ruby.framework/Headers"
# Compatibility cycles are safe because the copier never traverses links.
ln -s ruby "$source/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby"

./bin/jayotee tools/jyt_sdk_copy_tree.jyt "$source" "$destination" > "$tmp/copy.out"
[ "$(readlink "$destination/lib/clang/21.0.0")" = 21 ]
[ "$(readlink "$destination/System/Library/Frameworks/Ruby.framework/Versions/Current")" = 2.6 ]
[ "$(readlink "$destination/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby")" = ruby ]
grep -x resource "$destination/lib/clang/21/include/stddef.h" >/dev/null

escape="$tmp/escape"
mkdir -p "$escape/root/link" "$escape/outside"
ln -s ../../../outside "$escape/root/link/bad"
if ./bin/jayotee tools/jyt_sdk_copy_tree.jyt "$escape/root" "$escape/dest" >"$tmp/escape.out" 2>"$tmp/escape.err"; then
  echo 'SDK copy unexpectedly accepted a root-escaping symlink' >&2
  exit 1
fi
grep 'sdk_copy_link_escapes_root' "$tmp/escape.err" >/dev/null

printf 'normalized SDK tree copy regression ok internal_links=preserved escapes=rejected cycles=not-traversed\n'
