#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
clang=${JYT_WINDOWS_CLANG:-clang}
requested_linker=${JYT_WINDOWS_LINKER:-}
command -v "$clang" >/dev/null 2>&1 || { echo 'windows PE bootstrap requires clang for the COFF-object gate' >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# The Hey-owned writer is the dependency-free bootstrap: it must work without Homebrew LLVM/lld-link.
./bin/jayotee tools/jyt_pe_bootstrap.jyt "$tmp/bootstrap.exe" >/dev/null
magic=$(od -An -tx1 -N2 "$tmp/bootstrap.exe" | tr -d ' \n')
[ "$magic" = 4d5a ] || { echo "windows PE bootstrap has wrong DOS magic: $magic" >&2; exit 1; }
pe_magic=$(od -An -tx1 -j120 -N4 "$tmp/bootstrap.exe" | tr -d ' \n')
[ "$pe_magic" = 50450000 ] || { echo "windows PE bootstrap has wrong PE signature: $pe_magic" >&2; exit 1; }

cat >"$tmp/bootstrap.c" <<'SRC'
void mainCRTStartup(void) {}
SRC
"$clang" --target=x86_64-pc-windows-msvc -c "$tmp/bootstrap.c" -o "$tmp/bootstrap.obj"
coff_magic=$(od -An -tx1 -N2 "$tmp/bootstrap.obj" | tr -d ' \n')
[ "$coff_magic" = 6486 ] || { echo "windows COFF object has wrong machine magic: $coff_magic" >&2; exit 1; }

linker=''
linker_mode=''
if [ -n "$requested_linker" ]; then
  linker=$requested_linker
  case "$(basename "$linker")" in
    lld-link|lld-link.exe) linker_mode=link ;;
    *) linker_mode=flavor ;;
  esac
else
  for candidate in lld-link ld.lld lld; do
    if command -v "$candidate" >/dev/null 2>&1; then
      linker=$candidate
      case "$candidate" in
        lld-link) linker_mode=link ;;
        *) linker_mode=flavor ;;
      esac
      break
    fi
  done
fi

linker_receipt=unavailable
if [ -n "$linker" ] && command -v "$linker" >/dev/null 2>&1; then
  if [ "$linker_mode" = link ]; then
    "$linker" /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:"$tmp/lld-bootstrap.exe" "$tmp/bootstrap.obj"
  else
    "$linker" -flavor link /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:"$tmp/lld-bootstrap.exe" "$tmp/bootstrap.obj"
  fi
  lld_magic=$(od -An -tx1 -N2 "$tmp/lld-bootstrap.exe" | tr -d ' \n')
  [ "$lld_magic" = 4d5a ] || { echo "lld-linked Windows image has wrong magic: $lld_magic" >&2; exit 1; }
  linker_receipt=verified
fi

printf 'windows PE/COFF bootstrap regression ok target=windows-x64 triple=x86_64-pc-windows-msvc magic=MZ coff=AMD64 linker=%s\n' "$linker_receipt"
