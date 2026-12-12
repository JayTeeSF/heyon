#!/usr/bin/env sh
# SPDX-License-Identifier: MPL-2.0
# Fast regression test for the parameterized brand-sync & repeatable rebrand engine.
# Verifies:
#   1. brand-sync --check --render-docs on the repository
#   2. stdlib:Brand + Brand.i18n_catalog() spec (specs/language/996_brand_surface.jyt)
#   3. jayotee rebrand --dry-run (zero mutations)
#   4. Double-hop rebrand (jayotee -> zorblax -> quxlang) on a fixture with symlinks,
#      manifests, docs-src templates, and protected app-store version lines
#   5. gate_zero_brand.sh --forbid returns PASS (0/0/0/0) after each hop
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

JAYOTEE="$ROOT/bin/jayotee"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/jyt-rebrand-test.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

printf '[1/5] brand-sync --check --render-docs\n'
"$JAYOTEE" brand-sync --check --render-docs

printf '[2/5] stdlib:Brand spec\n'
"$JAYOTEE" test "$ROOT/specs/language/996_brand_surface.jyt"

# Prepare Zorblax and Quxlang brand manifests
cat > "$WORK/zorblax.json" <<'JSON'
{
  "lang_name": "Zorblax",
  "lang_slug": "zorblax",
  "lang_cli": "zorblax",
  "lang_alias": "zb",
  "lang_short_lower": "zbx",
  "lang_short_pascal": "Zbx",
  "lang_short_upper": "ZBX",
  "lang_env_prefix": "ZORBLAX",
  "lang_ext": ".zbx",
  "lang_tmpl_ext": ".ezbx",
  "lang_ui_ext": ".zbxx",
  "lang_mod_ext": ".zbxmod",
  "lang_pkg_prefix": "zbx_",
  "lang_manifest": "zbx-package.json",
  "lang_lockfile": "zbx.lock.json",
  "lang_native_manifest": "zbx.native.json",
  "lang_install_receipt": ".zbx-package-install.json",
  "lang_cache_dir": ".zbx",
  "lang_home_dir": ".zorblax",
  "lang_config_dir": ".config/zorblax",
  "lang_domain": "zorblax.example.org",
  "lang_site_domain": "zorblax.example.org",
  "lang_registry_url": "https://zorblax.example.org/packages/registry-v1.json",
  "lang_org": "ZorblaxOrg",
  "lang_repo": "ZorblaxOrg/zorblax",
  "lang_ops_repo": "ZorblaxOrg/zorblax-ops",
  "lang_coach_repo": "ZorblaxOrg/zorblax-coach",
  "lang_toolchain_image": "ghcr.io/ZorblaxOrg/zorblax-toolchain"
}
JSON

cat > "$WORK/quxlang.json" <<'JSON'
{
  "lang_name": "Quxlang",
  "lang_slug": "quxlang",
  "lang_cli": "quxlang",
  "lang_alias": "qx",
  "lang_short_lower": "qux",
  "lang_short_pascal": "Qux",
  "lang_short_upper": "QUX",
  "lang_env_prefix": "QUXLANG",
  "lang_ext": ".qux",
  "lang_tmpl_ext": ".equx",
  "lang_ui_ext": ".quxx",
  "lang_mod_ext": ".quxmod",
  "lang_pkg_prefix": "qux_",
  "lang_manifest": "qux-package.json",
  "lang_lockfile": "qux.lock.json",
  "lang_native_manifest": "qux.native.json",
  "lang_install_receipt": ".qux-package-install.json",
  "lang_cache_dir": ".qux",
  "lang_home_dir": ".quxlang",
  "lang_config_dir": ".config/quxlang",
  "lang_domain": "quxlang.example.org",
  "lang_site_domain": "quxlang.example.org",
  "lang_registry_url": "https://quxlang.example.org/packages/registry-v1.json",
  "lang_org": "QuxOrg",
  "lang_repo": "QuxOrg/quxlang",
  "lang_ops_repo": "QuxOrg/quxlang-ops",
  "lang_coach_repo": "QuxOrg/quxlang-coach",
  "lang_toolchain_image": "ghcr.io/QuxOrg/quxlang-toolchain"
}
JSON

# Build mini fixture simulating a full core+app repo
FIX="$WORK/fixture"
mkdir -p "$FIX/stdlib" "$FIX/runtime" "$FIX/bin" "$FIX/libexec/jyt" "$FIX/docs-src" "$FIX/app"
cp "$ROOT/brand.json" "$FIX/brand.json"
cat > "$FIX/stdlib/JytSample.jyt" <<'EOF'
import 'pkg:jyt_i18n'
module JytSample
  fn banner()
    return 'Jayotee runs with JAYOTEE_ROOT and JYT_LLVM_CC'
  end
end
EOF
cat > "$FIX/runtime/jyt_sample.h" <<'EOF'
#include "jyt_brand.h"
#define JYT_SAMPLE_OK 1
void jyt_sample_init(void);
EOF
cat > "$FIX/bin/jayotee" <<'EOF'
#!/usr/bin/env sh
echo jayotee
EOF
chmod +x "$FIX/bin/jayotee"
ln -s jayotee "$FIX/bin/jt"
cat > "$FIX/libexec/jyt/jyt-helper" <<'EOF'
#!/usr/bin/env sh
echo jyt-helper
EOF
cat > "$FIX/jyt-package.json" <<'EOF'
{"name": "jyt_demo", "entry": "stdlib/JytSample.jyt"}
EOF
cat > "$FIX/jyt.lock.json" <<'EOF'
{"registry": "https://jayotee.org/packages/registry-v1.json"}
EOF
cat > "$FIX/jyt.native.json" <<'EOF'
{"abi": "jyt_native_v2"}
EOF
cat > "$FIX/.jyt-package-install.json" <<'EOF'
{"cli": "jayotee"}
EOF
cat > "$FIX/docs-src/guide.md.ejyt" <<'EOF'
# <%= lang_name %> Guide
Run `<%= lang_cli %>` on `*<%= lang_ext %>` files.
EOF
cat > "$FIX/app/Info.plist" <<'EOF'
<key>CFBundleShortVersionString</key><string>1.2.3-jayotee-tag</string>
<key>CFBundleVersion</key><string>42-jyt</string>
<key>ToolName</key><string>jayotee</string>
EOF
cat > "$FIX/app/build.gradle" <<'EOF'
versionName "2.3.4-jayotee"
versionCode 99
ext.lang = "jayotee"
EOF

printf '[3/5] jayotee rebrand --dry-run makes zero mutations\n'
"$JAYOTEE" rebrand --from "$ROOT/brand.json" --to "$WORK/zorblax.json" --mode core --target "$FIX" --dry-run --report "$WORK/dry.json"
test -f "$FIX/stdlib/JytSample.jyt"
test -f "$FIX/jyt-package.json"
test -L "$FIX/bin/jt"
test -f "$WORK/dry.json"

printf '[4/5] Hop 1: jayotee -> zorblax (--apply + gate_zero_brand)\n'
"$JAYOTEE" rebrand --from "$ROOT/brand.json" --to "$WORK/zorblax.json" --mode core --target "$FIX" --apply --report "$WORK/hop1.json"
sh "$ROOT/test/gate_zero_brand.sh" --forbid "$ROOT/brand.json" --target "$FIX"
test -f "$FIX/stdlib/Brand.zbx"
test -f "$FIX/stdlib/ZbxSample.zbx"
test -f "$FIX/runtime/zbx_brand.h"
test -f "$FIX/runtime/zbx_sample.h"
test -f "$FIX/brand/locales/en.json"
test -f "$FIX/docs/guide.md"
test -f "$FIX/zbx-package.json"
test -f "$FIX/zbx.lock.json"
test -f "$FIX/zbx.native.json"
test -f "$FIX/.zbx-package-install.json"
test -f "$FIX/libexec/zbx/zbx-helper"
test "$(readlink "$FIX/bin/zb")" = "zorblax"
grep -Fq 'Zorblax Guide' "$FIX/docs/guide.md"
grep -Fq 'module ZbxSample' "$FIX/stdlib/ZbxSample.zbx"
grep -Fq 'pkg:zbx_i18n' "$FIX/stdlib/ZbxSample.zbx"
grep -Fq 'ZORBLAX_ROOT' "$FIX/stdlib/ZbxSample.zbx"
grep -Fq 'ZBX_LLVM_CC' "$FIX/stdlib/ZbxSample.zbx"
grep -Fq 'void zbx_sample_init(void);' "$FIX/runtime/zbx_sample.h"
# App-store version lines must stay immutable!
grep -Fq '<key>CFBundleShortVersionString</key><string>1.2.3-jayotee-tag</string>' "$FIX/app/Info.plist"
grep -Fq '<key>CFBundleVersion</key><string>42-jyt</string>' "$FIX/app/Info.plist"
grep -Fq '<key>ToolName</key><string>zorblax</string>' "$FIX/app/Info.plist"
grep -Fq 'versionName "2.3.4-jayotee"' "$FIX/app/build.gradle"
grep -Fq 'ext.lang = "zorblax"' "$FIX/app/build.gradle"

printf '[5/5] Hop 2: zorblax -> quxlang (--apply + double gate_zero_brand)\n'
"$JAYOTEE" rebrand --from "$WORK/zorblax.json" --to "$WORK/quxlang.json" --mode core --target "$FIX" --apply --report "$WORK/hop2.json"
sh "$ROOT/test/gate_zero_brand.sh" --forbid "$ROOT/brand.json" --target "$FIX"
sh "$ROOT/test/gate_zero_brand.sh" --forbid "$WORK/zorblax.json" --target "$FIX"
test -f "$FIX/stdlib/Brand.qux"
test -f "$FIX/stdlib/QuxSample.qux"
test -f "$FIX/runtime/qux_brand.h"
test -f "$FIX/runtime/qux_sample.h"
test -f "$FIX/docs/guide.md"
test -f "$FIX/qux-package.json"
test -f "$FIX/qux.lock.json"
test -f "$FIX/qux.native.json"
test -f "$FIX/.qux-package-install.json"
test -f "$FIX/libexec/qux/qux-helper"
test "$(readlink "$FIX/bin/qx")" = "quxlang"
grep -Fq 'Quxlang Guide' "$FIX/docs/guide.md"
grep -Fq 'module QuxSample' "$FIX/stdlib/QuxSample.qux"
grep -Fq 'pkg:qux_i18n' "$FIX/stdlib/QuxSample.qux"
grep -Fq 'QUXLANG_ROOT' "$FIX/stdlib/QuxSample.qux"
grep -Fq 'QUX_LLVM_CC' "$FIX/stdlib/QuxSample.qux"
grep -Fq 'void qux_sample_init(void);' "$FIX/runtime/qux_sample.h"
# App-store version lines still immutable after two hops!
grep -Fq '<key>CFBundleShortVersionString</key><string>1.2.3-jayotee-tag</string>' "$FIX/app/Info.plist"
grep -Fq 'versionName "2.3.4-jayotee"' "$FIX/app/build.gradle"
grep -Fq 'ext.lang = "quxlang"' "$FIX/app/build.gradle"

printf 'regression_rebrand_engine: PASS (brand-sync + stdlib:Brand + dry-run + double-hop jayotee->zorblax->quxlang)\n'
