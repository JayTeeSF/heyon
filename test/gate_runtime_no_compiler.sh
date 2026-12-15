#!/bin/sh
# The runtime every program links carries no way to run a compiler (Maintainer: production binaries carry no
# compiler and can never compile new Hey code). Checked on the runtime OBJECT, not its source:
#   1. the object's C-string section (Mach-O __TEXT,__cstring; ELF .rodata*) names no compiler executable or
#      compiler command: heyc, bin/heyc, heyc-bootstrap, hey-selfc, the pipeline, hey-toolchain, stage0-build, link-ll;
#   2. its symbol table defines no compiler entry point (heyc_*, hey_selfc_*).
# RED control: an object holding the literal "./bin/heyc %s" is refused by check 1.
#   sh test/gate_runtime_no_compiler.sh [runtime object]   (default: build/hey_runtime.o)
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OBJECT=${1:-$ROOT/build/hey_runtime.o}
[ -f "$OBJECT" ] || { echo "runtime no-compiler: $OBJECT is missing; run make" >&2; exit 2; }
WORK=$(mktemp -d "${TMPDIR:-/tmp}/hey-runtime-compiler.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

# The NUL-separated literals of the object's read-only string data, one per line.
literals() {
  if command -v otool > /dev/null 2>&1; then
    otool -X -s __TEXT __cstring -V "$1" | sed 's/^[0-9a-f]*[[:space:]]*//'
  else
    for section in $(readelf -S -W "$1" | sed -n 's/.*\] \(\.rodata[^ ]*\) .*/\1/p'); do
      objcopy -O binary --only-section="$section" "$1" "$WORK/section.bin" 2>/dev/null && tr '\0' '\n' < "$WORK/section.bin"
    done
  fi
}

check() {
  object=$1
  bad=$(literals "$object" | grep -E '(^|[^A-Za-z0-9_])(bin/heyc|heyc-bootstrap|heyc( |$)|hey-selfc|hey-toolchain|stage0-build|link-ll)' || true)
  if [ -n "$bad" ]; then echo "compiler reference in $object:"; echo "$bad" | sed 's/^/  /'; return 1; fi
  defined=$(nm "$object" 2>/dev/null | awk '$2 ~ /^[TtDdSs]$/ {print $3}' | sed 's/^_//' | grep -E '^(heyc_|hey_selfc_)' || true)
  if [ -n "$defined" ]; then echo "compiler entry points defined in $object:"; echo "$defined" | sed 's/^/  /'; return 1; fi
  return 0
}

printf '#include <stdio.h>\nconst char *hey_red(const char *p) { static char b[64]; snprintf(b, sizeof b, "./bin/heyc %%s", p); return b; }\n' > "$WORK/red.c"
${CC:-cc} -c "$WORK/red.c" -o "$WORK/red.o"
if check "$WORK/red.o" > /dev/null; then echo 'runtime no-compiler: FAIL: RED control holding "./bin/heyc %s" was accepted' >&2; exit 1; fi

if check "$OBJECT"; then
  echo "runtime no-compiler: PASS: $OBJECT names no compiler executable or command and defines no compiler entry point"
else
  echo "runtime no-compiler: FAIL" >&2
  exit 1
fi
