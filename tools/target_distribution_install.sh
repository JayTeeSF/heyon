#!/bin/sh
set -eu

source_root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
version=$(cat "$source_root/VERSION.txt")
target=$(cat "$source_root/TARGET.txt")
prefix=${HOME:?HOME is required}/.local/hey
bin_dir=$HOME/.local/bin

usage() {
  cat <<'HELP'
Install this Hey target archive.

Usage:
  ./install.sh [--user]
  ./install.sh --system
  ./install.sh --prefix DIR --bin-dir DIR

--user installs under ~/.local/hey/VERSION and links commands in ~/.local/bin.
--system installs under /opt/hey/VERSION and links commands in /usr/local/bin.
HELP
}

verify_checksums() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum -c SHA256SUMS
    return
  fi
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 -c SHA256SUMS
    return
  fi
  echo 'install.sh: SHA-256 verification requires sha256sum or macOS shasum' >&2
  exit 69
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --user)
      prefix=$HOME/.local/hey
      bin_dir=$HOME/.local/bin
      shift
      ;;
    --system)
      prefix=/opt/hey
      bin_dir=/usr/local/bin
      shift
      ;;
    --prefix)
      [ "$#" -ge 2 ] || { echo 'install.sh: --prefix requires a directory' >&2; exit 64; }
      prefix=$2
      shift 2
      ;;
    --bin-dir)
      [ "$#" -ge 2 ] || { echo 'install.sh: --bin-dir requires a directory' >&2; exit 64; }
      bin_dir=$2
      shift 2
      ;;
    --help|-h|help)
      usage
      exit 0
      ;;
    *)
      echo "install.sh: unknown option: $1" >&2
      usage >&2
      exit 64
      ;;
  esac
done

command -v mktemp >/dev/null 2>&1 || { echo 'install.sh: mktemp is required' >&2; exit 69; }

(
  cd "$source_root"
  verify_checksums
)

mkdir -p "$prefix" "$bin_dir"
final=$prefix/$version
stage=$(mktemp -d "$prefix/.hey-$version.XXXXXX")
backup=$prefix/.hey-$version.previous.$$
cleanup() {
  rm -rf "$stage"
}
trap cleanup EXIT HUP INT TERM

cp -a "$source_root/." "$stage/"
printf '%s\n' "$bin_dir" > "$stage/.jyt-install-bin-dir"
printf '%s\n' "$prefix" > "$stage/.jyt-install-prefix"

if [ -e "$backup" ]; then
  rm -rf "$backup"
fi
if [ -e "$final" ]; then
  mv "$final" "$backup"
fi
if ! mv "$stage" "$final"; then
  if [ -e "$backup" ]; then
    mv "$backup" "$final"
  fi
  exit 1
fi
trap - EXIT HUP INT TERM
if [ -e "$backup" ]; then
  rm -rf "$backup"
fi

while IFS= read -r command_name; do
  [ -n "$command_name" ] || continue
  [ -x "$final/bin/$command_name" ] || {
    echo "install.sh: missing executable bin/$command_name" >&2
    exit 65
  }
  ln -sfn "$final/bin/$command_name" "$bin_dir/$command_name"
done < "$final/PUBLIC-COMMANDS.txt"

printf 'Hey %s installed for %s\n' "$version" "$target"
printf 'root=%s\n' "$final"
printf 'bin_dir=%s\n' "$bin_dir"
printf 'Add %s to PATH if it is not already present.\n' "$bin_dir"
