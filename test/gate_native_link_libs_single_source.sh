#!/usr/bin/env bash
# One source for the platform libraries a direct native link of the Hey runtime needs. The product takes them from
# the Makefile's JYT_NATIVE_LOADER_LIBS (-ldl -lm on Linux, nothing elsewhere; tc_native_link_args mirrors it in the
# toolchain). A gate or tool that links build/jyt_runtime.o or the runtime bundle with cc/clang reads the same value
# through tools/native_link_libs.sh (shell) or tools/native_link_libs.jyt (Hey), never a list of its own. Linux row
# 165: a C contract linked the runtime without -lm and failed on "undefined trunc@@GLIBC_2.2.5".
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
fail() { echo "native-link-libs gate: FAIL: $*" >&2; exit 1; }

[ -f tools/native_link_libs.sh ] || fail "tools/native_link_libs.sh is missing"
[ -f tools/native_link_libs.jyt ] || fail "tools/native_link_libs.jyt is missing"
linux="$(make -s --no-print-directory UNAME_S=Linux print-native-link-libs)" || fail "make print-native-link-libs failed"
[ "$linux" = "-ldl -lm" ] || fail "Linux libs are '$linux', want '-ldl -lm'"
darwin="$(make -s --no-print-directory UNAME_S=Darwin print-native-link-libs)"
[ -z "$darwin" ] || fail "Darwin libs are '$darwin', want none"
host="$(make -s --no-print-directory print-native-link-libs)"
shell_libs="$(sh tools/native_link_libs.sh)"
[ "$shell_libs" = "$host" ] || fail "shell helper says '$shell_libs', Makefile says '$host'"
JYT_BIN="${JYT_BIN:-$ROOT/build/jayotee}"
[ -x "$JYT_BIN" ] || JYT_BIN="$ROOT/bin/jayotee"
hey_libs="$("$JYT_BIN" "$ROOT/tools/native_link_libs.jyt")"
[ "$hey_libs" = "$host" ] || fail "Hey helper says '$hey_libs', Makefile says '$host'"

# Every test or tool that links natively against the TLS libraries (the runtime's link signature) also carries the
# platform libraries. Exempt: assertions about the product's own argv, and an Apple-only closure that links no TLS.
exempt=' test/gate_native_link_libs_single_source.sh '
missing=''
for f in $(git ls-files test tools | xargs grep -lE "lssl|jayotee-openssl-flags['\", ]*libs|TLS_LIBS|tls_libs|tls_flags" 2>/dev/null); do
  case "$exempt" in *" $f "*) continue ;; esac
  grep -qE 'native_link_libs|NativeLinkLibs|NATIVE_LOADER_LIBS|-ldl|-lm\b' "$f" || missing="$missing $f"
done
[ -z "$missing" ] || fail "links without the platform libraries:$missing"
echo "native-link-libs gate: PASS (host libs: '${host}')"
