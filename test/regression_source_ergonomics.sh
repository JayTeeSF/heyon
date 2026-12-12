#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp_fixture="test/fixtures/source_ergonomics_violation_tmp.jyt"
lock_dir="build/.source_ergonomics_regression.lock"
mkdir -p build
lock_waits=0
while ! mkdir "$lock_dir" 2>/dev/null; do
  sleep 0.2
  lock_waits=$((lock_waits + 1))
  [ "$lock_waits" -lt 600 ] || { echo 'source_ergonomics: timed out waiting for lock' >&2; exit 1; }
done
cleanup() { rm -f "$tmp_fixture"; rmdir "$lock_dir" 2>/dev/null || true; }
trap cleanup EXIT HUP INT TERM

[ -x build/jyt-selfc ] || { echo 'source_ergonomics: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build tools/check_source_ergonomics.jyt -o build/check-source-ergonomics >/dev/null
build/check-source-ergonomics > build/source-ergonomics.out
grep 'source ergonomics audit ok' build/source-ergonomics.out >/dev/null

cat > "$tmp_fixture" <<'HEY'
# Files.exists?('missing') == false is documentation, not executable source.
program
  says "false == Files.exists?('missing'); Files.exists('legacy') is a quoted example"
end
HEY
build/check-source-ergonomics > build/source-ergonomics-literals.out
grep 'source ergonomics audit ok' build/source-ergonomics-literals.out >/dev/null

cat > "$tmp_fixture" <<'HEY'
program
  if false == Files.exists?('missing')
    says 'missing'
  end
end
HEY

if build/check-source-ergonomics > build/source-ergonomics-negative.out 2>&1; then
  echo 'source ergonomics regression: boolean comparison fixture was accepted' >&2
  exit 1
fi
grep 'use unary !' build/source-ergonomics-negative.out >/dev/null
rm -f "$tmp_fixture"

cat > "$tmp_fixture" <<'HEY'
program
  says Files.exists('missing')
end
HEY

if build/check-source-ergonomics > build/source-ergonomics-legacy.out 2>&1; then
  echo 'source ergonomics regression: legacy predicate fixture was accepted' >&2
  exit 1
fi
grep 'predicate facade ending in ?' build/source-ergonomics-legacy.out >/dev/null
rm -f "$tmp_fixture"

cat > "$tmp_fixture" <<'HEY'
program
  says 'alpha'
  says 'beta'
  says 'gamma'
end
HEY

if build/check-source-ergonomics > build/source-ergonomics-output.out 2>&1; then
  echo 'source ergonomics regression: consecutive says fixture was accepted' >&2
  exit 1
fi
grep 'heredoc-backed print' build/source-ergonomics-output.out >/dev/null
rm -f "$tmp_fixture"

cat > "$tmp_fixture" <<'HEY'
program
  print "Tool\n\nUsage:\n  tool run\n"
end
HEY

if build/check-source-ergonomics > build/source-ergonomics-help.out 2>&1; then
  echo 'source ergonomics regression: escaped multiline help fixture was accepted' >&2
  exit 1
fi
grep 'multiline help text' build/source-ergonomics-help.out >/dev/null

printf 'source ergonomics regression ok predicate_suffix=true unary_negation=true multiline_output=true repository_wide=true\n'
