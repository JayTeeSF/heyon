#!/usr/bin/env sh
# A published package names its public surface: `hey package pack` (the release step of publish) refuses any
# module listed in the manifest whose module has no `exposes` line. The fact comes from the module's syntax tree,
# so a comment or string that mentions `exposes` does not count. Scripts and apps are not packed and are unchanged.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d)"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT HUP INT TERM
failed=0
fail() { echo "gate_package_publish_exposes: FAIL $*" >&2; failed=1; }

make_package() { # dir main_source
  mkdir -p "$1/src"
  cat > "$1/jyt-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "surface_demo",
  "version": "1.0.0",
  "description": "Published surface regression",
  "modules": {"main": "src/main.jyt", "extra": "src/extra.jyt"},
  "files": ["src/main.jyt", "src/extra.jyt"],
  "dependencies": {}
}
JSON
  printf '%s' "$2" > "$1/src/main.jyt"
  cat > "$1/src/extra.jyt" <<'HEY'
module SurfaceExtra
  exposes twice
  fn twice(n)
    return n * 2
  end
end
HEY
}

# 1. No `exposes` line, only a comment and a string mentioning it: refused, naming the file and the module.
make_package "$TMP/bare" "# exposes value (a comment is not a declaration)
module SurfaceDemo
  fn value()
    return 'exposes value'
  end
end
"
if "$ROOT/bin/jayotee" package pack "$TMP/bare" --out "$TMP/bare/dist" > "$TMP/bare.out" 2> "$TMP/bare.err"; then
  fail "a module without an exposes line was packed"
elif ! grep -q "package_surface_undeclared" "$TMP/bare.err" || ! grep -q "src/main.jyt" "$TMP/bare.err" \
    || ! grep -q "module SurfaceDemo has no \`exposes\` line" "$TMP/bare.err"; then
  fail "refusal message: $(cat "$TMP/bare.err")"
else
  echo "ok   module without exposes is refused: $(head -1 "$TMP/bare.err")"
fi
[ ! -e "$TMP/bare/dist" ] || fail "a refused pack wrote $TMP/bare/dist"

# 2. Two modules in one file, one of them bare: refused, naming the bare one.
make_package "$TMP/mixed" "module SurfaceDemo
  exposes value
  fn value()
    return 1
  end
end

module SurfaceHidden
  fn helper()
    return 2
  end
end
"
if "$ROOT/bin/jayotee" package pack "$TMP/mixed" --out "$TMP/mixed/dist" > /dev/null 2> "$TMP/mixed.err"; then
  fail "a file with one bare module was packed"
elif ! grep -q "module SurfaceHidden has no" "$TMP/mixed.err" || grep -q "module SurfaceDemo has no" "$TMP/mixed.err"; then
  fail "mixed refusal names the wrong module: $(cat "$TMP/mixed.err")"
else
  echo "ok   the bare module of two is named"
fi

# 3. Every module declares its surface: packed.
make_package "$TMP/good" "module SurfaceDemo
  exposes value
  fn value()
    return 1
  end
end
"
if "$ROOT/bin/jayotee" package pack "$TMP/good" --out "$TMP/good/dist" > "$TMP/good.out" 2> "$TMP/good.err" \
    && [ -f "$TMP/good/dist/surface_demo-1.0.0.zip" ]; then
  echo "ok   declared surface packs"
else
  fail "declared surface did not pack: $(cat "$TMP/good.err")"
fi

# 4. Scripts and apps are unchanged: a program with no exposes line still runs.
cat > "$TMP/app.jyt" <<'HEY'
module Local
  fn value()
    return 'app runs'
  end
end
program
  says Local.value()
end
HEY
if [ "$("$ROOT/bin/jayotee" "$TMP/app.jyt" 2>&1)" = "app runs" ]; then
  echo "ok   an app without exposes runs"
else
  fail "app without exposes no longer runs"
fi

# 5. A new package from `hey package init` packs as generated.
if "$ROOT/bin/jayotee" package init init_demo --path "$TMP/init_demo" > /dev/null 2> "$TMP/init.err" \
    && "$ROOT/bin/jayotee" package pack "$TMP/init_demo" --out "$TMP/init_demo/dist" > /dev/null 2> "$TMP/init_pack.err"; then
  echo "ok   hey package init output packs"
else
  fail "init output does not pack: $(cat "$TMP/init.err" "$TMP/init_pack.err" 2>/dev/null)"
fi

if [ "$failed" -ne 0 ]; then echo "gate_package_publish_exposes: FAIL" >&2; exit 1; fi
echo "gate_package_publish_exposes: PASS"
