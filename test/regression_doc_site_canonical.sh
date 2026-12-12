#!/usr/bin/env sh
# Every absolute site URL the generator emits must resolve to the canonical origin; github.io strings elsewhere in docs/ are out of scope, since they name the repository or local output paths.
set -eu
cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

ORIGIN="${JYT_DOCS_ORIGIN:-https://hey-lang.org}"
BASE_PATH="${JYT_DOCS_BASE_PATH:-/docs}"
BASE="${ORIGIN%/}${BASE_PATH}"

out="build/regression-doc-site-canonical"
site="$out/site"
rm -rf "$out"
mkdir -p "$out"

./bin/jayotee doc-site --source . --out "$site" --kind developers --theme water --layout sidebar --jobs 2 >"$out/docs.out"

pages=0
fail=0

# A. canonical link, one per generated page (the site-root *.html only; site/learn/ is copied verbatim and owned by test/regression_learning_portal.sh).
for page in "$site"/*.html; do
  name=$(basename "$page")
  pages=$((pages + 1))

  want="<link rel=\"canonical\" href=\"$BASE/$name\">"
  if ! grep -F "$want" "$page" >/dev/null; then
    echo "FAIL missing or wrong canonical link: $name" >&2
    echo "  want: $want" >&2
    echo "  got:  $(grep -o '<link rel="canonical"[^>]*>' "$page" | head -1)" >&2
    fail=1
  fi

  count=$(grep -c '<link rel="canonical"' "$page" || true)
  if [ "$count" != "1" ]; then
    echo "FAIL expected exactly 1 canonical link in $name, found $count" >&2
    fail=1
  fi
done

if [ "$pages" -lt 5 ]; then
  echo "FAIL generated too few pages to be a meaningful check: $pages" >&2
  fail=1
fi

# No canonical link anywhere in the generated site may point off the canonical origin.
if grep -rho '<link rel="canonical"[^>]*>' "$site" | grep -v "href=\"$ORIGIN/" >/dev/null; then
  echo 'FAIL canonical link with a non-canonical origin:' >&2
  grep -rho '<link rel="canonical"[^>]*>' "$site" | grep -v "href=\"$ORIGIN/" >&2
  fail=1
fi

# --- A2. the origin is configurable in the generator and defaults to https://hey-lang.org
if ! grep -q 'https://hey-lang\.org' stdlib/Docs.jyt; then
  echo 'FAIL stdlib/Docs.jyt no longer defaults to https://hey-lang.org' >&2
  fail=1
fi
if ! grep -q "Env\.default('JYT_DOCS_ORIGIN'" stdlib/Docs.jyt; then
  echo 'FAIL stdlib/Docs.jyt docs_canonical_origin() no longer reads JYT_DOCS_ORIGIN' >&2
  fail=1
fi
if ! grep -q 'MUST be built from' stdlib/Docs.jyt; then
  echo 'FAIL stdlib/Docs.jyt lost the canonical-domain rule comment' >&2
  fail=1
fi

# B. Ban the constructs outright rather than guarding them with @supports, which tests parseability only: mobile WebKit parses color-mix() and system color keywords but fails to resolve them at computed-value time, unsetting the whole declaration.
hazard_re='color-mix[[:space:]]*\(|oklch[[:space:]]*\(|oklab[[:space:]]*\(|[^a-zA-Z-]lab[[:space:]]*\(|[^a-zA-Z-]lch[[:space:]]*\(|light-dark[[:space:]]*\('
# Delimiter before AND after, so the keyword is a whole value token: minified CSS writes `background:canvas` with no space after the colon.
sysfmt='[:,[:space:]][[:space:]]*(canvas|canvastext|linktext|visitedtext|activetext|buttonface|buttontext|buttonborder|field|fieldtext|highlight|highlighttext|selecteditem|selecteditemtext|mark|marktext|graytext|accentcolor|accentcolortext)[^a-zA-Z0-9_-]'

scan_css() {
  label="$1"
  src="$2"
  # Strip CSS comments first, or the comments explaining the ban match their own banned constructs.
  file="$out/scan.css"
  perl -0pe 's{/\*.*?\*/}{}gs' "$src" >"$file"
  if grep -Ei "$hazard_re" "$file" >/dev/null; then
    echo "FAIL banned color function in $label (unresolvable at computed-value time on mobile WebKit):" >&2
    grep -Eni "$hazard_re" "$file" | head -5 >&2
    fail=1
  fi
  if grep -Ei "$sysfmt" "$file" >/dev/null; then
    echo "FAIL system color keyword in $label (same computed-value hazard):" >&2
    grep -Eni "$sysfmt" "$file" | head -5 >&2
    fail=1
  fi
  # An undefined custom property makes var() unresolvable, unsetting the declaration exactly like the banned functions do.
  grep -o -- '--[a-zA-Z0-9_-]*[[:space:]]*:' "$file" | sed 's/[[:space:]]*:$//' | sort -u >"$out/defs"
  grep -o 'var([[:space:]]*--[a-zA-Z0-9_-]*' "$file" | sed 's/var([[:space:]]*//' | sort -u >"$out/uses"
  undef=$(comm -13 "$out/defs" "$out/uses")
  if [ -n "$undef" ]; then
    echo "FAIL undefined custom property used in $label: $undef" >&2
    fail=1
  fi
}

# The generator's stylesheet as actually emitted, not as written in source.
sed -n '/<style>/,/<\/style>/p' "$site/index.html" >"$out/generated.css"
scan_css 'generated doc-site page CSS' "$out/generated.css"

# Every stylesheet shipped with the learning portal, from the repo and as copied into the site.
scan_css 'learning/portal/assets/style.css' learning/portal/assets/style.css
if [ -f "$site/learn/assets/style.css" ]; then
  scan_css 'published learn/assets/style.css' "$site/learn/assets/style.css"
fi

# color-scheme stays on :root: it is what makes one translucent rgba() fill read correctly over both page backgrounds.
if ! grep -q 'color-scheme: light dark' learning/portal/assets/style.css; then
  echo 'FAIL learning portal lost color-scheme: light dark' >&2
  fail=1
fi

# Responsive layout must survive the color work: grids collapse to one column on narrow screens.
if ! grep -q 'grid-template-columns: 1fr' learning/portal/assets/style.css; then
  echo 'FAIL learning portal lost its single-column narrow-screen collapse' >&2
  fail=1
fi
if ! grep -q '@media (max-width: 850px)' learning/portal/assets/style.css; then
  echo 'FAIL learning portal lost its narrow-screen media query' >&2
  fail=1
fi
if ! grep -q '@media(max-width:860px)' "$out/generated.css"; then
  echo 'FAIL generated doc-site CSS lost its narrow-screen media query' >&2
  fail=1
fi
if ! grep -q 'docs-layout-sidebar{display:block}' "$out/generated.css"; then
  echo 'FAIL generated doc-site CSS no longer collapses the sidebar grid on narrow screens' >&2
  fail=1
fi

# C. water.css is still loaded from the CDN, so the generator's inline stylesheet must be emitted AFTER the CDN link: that ordering is what keeps a dead CDN from leaving a page unstyled.
for page in "$site/index.html"; do
  if ! grep -q 'cdn.jsdelivr.net/npm/water.css' "$page"; then
    echo 'FAIL water theme no longer references the CDN stylesheet' >&2
    fail=1
  fi
  if ! grep -q '<style>' "$page"; then
    echo 'FAIL water theme page carries no inline stylesheet fallback' >&2
    fail=1
  fi
  # inline <style> must come after the CDN link so local rules win.
  cdn_line=$(grep -n 'cdn.jsdelivr.net/npm/water.css' "$page" | head -1 | cut -d: -f1)
  style_line=$(grep -n '<style>' "$page" | head -1 | cut -d: -f1)
  if [ "$style_line" -lt "$cdn_line" ]; then
    echo "FAIL inline stylesheet precedes the CDN link (line $style_line < $cdn_line)" >&2
    fail=1
  fi
done

if [ "$fail" != "0" ]; then
  echo 'doc site canonical regression FAILED' >&2
  exit 1
fi

echo "doc site canonical regression ok pages=$pages origin=$ORIGIN css_recipe=applied"
