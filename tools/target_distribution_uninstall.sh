#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
version=$(cat "$root/VERSION.txt")
[ -f "$root/.jyt-install-bin-dir" ] || {
  echo 'uninstall.sh: this archive copy was not installed by install.sh' >&2
  exit 65
}
bin_dir=$(cat "$root/.jyt-install-bin-dir")

while IFS= read -r command_name; do
  [ -n "$command_name" ] || continue
  link=$bin_dir/$command_name
  if [ -L "$link" ]; then
    destination=$(readlink "$link" || true)
    if [ "$destination" = "$root/bin/$command_name" ]; then
      rm -f "$link"
    fi
  fi
done < "$root/PUBLIC-COMMANDS.txt"

cd /
rm -rf "$root"
printf 'Hey %s removed\n' "$version"
