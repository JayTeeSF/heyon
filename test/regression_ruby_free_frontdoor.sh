#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
if [ ! -x build/jayotee ] || [ ! -x build/jyt-full ]; then
  [ -x build/bootstrap ] || { mkdir -p build && "${CC:-cc}" -O2 -std=c11 bootstrap.c -o build/bootstrap; }
  ./build/bootstrap >/dev/null
fi
TMP="build/no-host-language-frontdoor"
rm -rf "$TMP"
mkdir -p "$TMP"
for command_name in ruby python python3; do
  cat > "$TMP/$command_name" <<EOF_SHIM
#!/usr/bin/env sh
echo "$command_name must not be used by the ordinary Hey front door" >&2
exit 99
EOF_SHIM
  chmod +x "$TMP/$command_name"
done

PATH="$ROOT/$TMP:$PATH" ./bin/jayotee --version | grep "^$(./bin/subcmds/jayotee-version current)$" >/dev/null
PATH="$ROOT/$TMP:$PATH" ./bin/jayotee examples/hello.jyt | grep 'Hello, world' >/dev/null
PATH="$ROOT/$TMP:$PATH" ./bin/jayotee test examples/hello.jyt | grep 'PASS: hello world' >/dev/null

# Maintainer generators may use Ruby; an ordinary compiler build plan must not invoke Ruby or Python.
make -B -n build/jyt-selfc >"$TMP/build-plan.txt"
if grep -E '(^|[[:space:]/])(ruby|python3?)([[:space:]]|$)' "$TMP/build-plan.txt" >/dev/null; then
  echo 'ordinary compiler build plan invokes a host scripting language' >&2
  cat "$TMP/build-plan.txt" >&2
  exit 1
fi

printf '%s\n' 'PASS: ordinary Hey use and compiler builds require no Ruby or Python'
