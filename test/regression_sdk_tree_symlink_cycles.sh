#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

source="$tmp/MacOSX.sdk"
destination="$tmp/copied-sdk"
mkdir -p "$source/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby"
printf 'ruby header marker\n' > "$source/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby.h"
ln -s . "$source/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby"
ln -s 2.6 "$source/System/Library/Frameworks/Ruby.framework/Versions/Current"
ln -s Versions/Current/Headers "$source/System/Library/Frameworks/Ruby.framework/Headers"

./bin/subcmds/jayotee-copy-tree-preserving-links "$source" "$destination"

ruby_cycle="$destination/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby"
current="$destination/System/Library/Frameworks/Ruby.framework/Versions/Current"
headers="$destination/System/Library/Frameworks/Ruby.framework/Headers"

[ -L "$ruby_cycle" ] || { echo 'SDK tree copy dereferenced the Ruby header cycle' >&2; exit 1; }
[ "$(readlink "$ruby_cycle")" = . ] || { echo 'SDK tree copy changed the Ruby header link target' >&2; exit 1; }
[ -L "$current" ] || { echo 'SDK tree copy lost the Current compatibility link' >&2; exit 1; }
[ -L "$headers" ] || { echo 'SDK tree copy lost the framework Headers compatibility link' >&2; exit 1; }
[ -f "$destination/System/Library/Frameworks/Ruby.framework/Versions/2.6/Headers/ruby/ruby.h" ] || { echo 'SDK tree copy lost regular files' >&2; exit 1; }

printf 'SDK tree symlink-cycle regression ok preserved=true\n'
