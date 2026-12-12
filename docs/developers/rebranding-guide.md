# Repeatable Brand Architecture and Rebranding Playbook

This guide documents the single-source brand architecture of Jayotee and the deterministic, repeatable procedure for rebranding the entire ecosystem from any brand configuration (`brand.json`) to any new brand — and doing so again cleanly without accumulated drift.

## 1. Single-Source Brand Architecture

All brand identifiers originate from one canonical file at the repository root: `brand.json`.

```text
brand.json (28 canonical keys)
  │
  ├── jayotee brand-sync --write [--render-docs]
  │     ├── stdlib/Brand.jyt          (pure stdlib:Brand accessors + Brand.i18n_catalog())
  │     ├── runtime/jyt_brand.h     (C11 #define constants included by jyt_runtime.h)
  │     ├── brand/locales/en.json       (pkg:jyt_i18n-compatible English catalog)
  │     └── README.md, TRADEMARKS.md, docs/**/*.md  (rendered from *.ejyt templates)
  │
  └── jayotee rebrand --from OLD.json --to NEW.json --mode <layer> --target <dir> [--dry-run|--apply]
        ├── Phase A: Boundary-safe content rewrites (longest-first, version-line-protected)
        ├── Phase B: Bottom-up path, filename, and symlink renames
        └── Phase C: Automatic core derived sync (Brand stdlib, C header, locale JSON, docs)
```

### Canonical `brand.json` Schema

| Key | Current Value | Purpose |
|---|---|---|
| `lang_name` | `Jayotee` | Human-facing display name |
| `lang_slug` | `jayotee` | Lowercase repository/directory slug |
| `lang_cli` | `jayotee` | Primary CLI executable name |
| `lang_alias` | `jt` | Short CLI alias (`bin/jt -> jayotee`) |
| `lang_short_lower` | `jyt` | Lowercase C/tool/dir prefix (`jyt_`, `libexec/jyt`) |
| `lang_short_pascal` | `Jyt` | PascalCase module/type prefix (`JytHir`, `JytValue`) |
| `lang_short_upper` | `JYT` | Uppercase C macro & short env prefix (`JYT_`) |
| `lang_env_prefix` | `JAYOTEE` | Long env var prefix (`JAYOTEE_ROOT`, `JAYOTEE_CACHE_HOME`) |
| `lang_ext` | `.jyt` | Primary source file extension |
| `lang_tmpl_ext` | `.ejyt` | Embedded template file extension |
| `lang_ui_ext` | `.jytx` | Declarative UI source extension |
| `lang_mod_ext` | `.jytmod` | Compiled module artifact extension |
| `lang_pkg_prefix` | `jyt_` | Package namespace prefix (`pkg:jyt_*`) |
| `lang_manifest` | `jyt-package.json` | Package manifest filename |
| `lang_lockfile` | `jyt.lock.json` | Package lockfile filename |
| `lang_native_manifest` | `jyt.native.json` | Native FFI extension manifest filename |
| `lang_install_receipt` | `.jyt-package-install.json` | Installed package receipt filename |
| `lang_cache_dir` | `.jyt` | Project-local package/build cache directory |
| `lang_home_dir` | `.jayotee` | User toolchain install directory (`~/.jayotee`) |
| `lang_config_dir` | `.config/jayotee` | User configuration directory (`~/.config/jayotee`) |
| `lang_domain` | `jayotee.org` | Canonical language domain |
| `lang_site_domain` | `jayotee.org` | Documentation and package site domain |
| `lang_registry_url` | `https://jayotee.org/packages/registry-v1.json` | Canonical package registry index URL |
| `lang_org` | owner of `JayTeeSF/jayotee` | Repository organization / owner |
| `lang_repo` | `JayTeeSF/jayotee` | Core language repository |
| `lang_ops_repo` | `JayTeeSF/jayotee-ops` | Operations, auditors, and release verification repository |
| `lang_coach_repo` | `JayTeeSF/jayotee-coach` | Local language coach & knowledge-base repository |
| `lang_toolchain_image` | `ghcr.io/JayTeeSF/jayotee-toolchain` | OCI toolchain container image reference |

### Consuming Brand Metadata in Applications and Tools

- **Jayotee code**: `import 'stdlib:Brand'` exposes pure accessors (`Brand.name()`, `Brand.cli()`, `Brand.ext()`, `Brand.all()`, etc.) plus `Brand.i18n_catalog()` returning an `{en: {...}}` record directly consumable by `pkg:jyt_i18n` (`I18n.t` / `I18n.format`).
- **C runtime / native extensions**: `#include "jyt_brand.h"` (automatically included by `jyt_runtime.h`) provides `JYT_BRAND_*` macros.
- **External UIs / web frontends / localization**: load `brand/locales/en.json` as the baseline catalog and layer additional locales beside it.
- **Documentation**: edit `docs-src/**/*.ejyt`, `README.md.ejyt`, or `TRADEMARKS.md.ejyt`, then run:

```sh
jayotee brand-sync --write --render-docs
jayotee brand-sync --check --render-docs
```

---

## 2. Six-Stage Topological Cutover Order

Never rebrand downstream repositories before upstream compilers, ABI headers, and packages are rebuilt and verified. Use `jayotee rebrand` directly per repository or run the ecosystem wrapper in `JayTeeSF/jayotee-ops`:

```sh
# Preview across a workspace (dry-run is the default)
./bin/rebrand-ecosystem --from old-brand.json --to new-brand.json --workspace /path/to/workspace

# Apply in strict 6-stage topological order
./bin/rebrand-ecosystem --from old-brand.json --to new-brand.json --workspace /path/to/workspace --apply
```

The six required stages are:

1. **Stage 1 — Core Toolchain (`--mode core`)**
   - Run `jayotee rebrand --from old.json --to new.json --mode core --target <core-repo> --apply`.
   - Rebuild the compiler from C seed (`./build/bootstrap`), verify `stage2 == stage3` (`fixpoint=verified`), refresh the committed seed (`./build/bootstrap update-seed`), and install a clean self-contained slim SDK into `~/<new_home_dir>` (`./install.sh --slim`).
   - Confirm `<new_cli> doctor` reports `READY` and `0` old-brand binaries remain in `~/<new_home_dir>/bin`.
2. **Stage 2 — Packages, Native Extensions & Registry (`--mode package`)**
   - Rebrand all `<old_pkg_prefix>*` package repositories in dependency order (pure utility packages first, then native C/ObjC/JNI/Win32 extensions, then UI/web frameworks).
   - Regenerate native ABI shims (`<new_cli> native generate <new_native_manifest>`), rebuild native `.dylib`/`.so`/`.a` binaries against the new SDK headers, and republish a single-version canonical `registry-v1.json`.
3. **Stage 3 — Coach, Knowledge Base & Smell Auditor (`--mode coach`)**
   - Rebrand the coach repository and its `brand.json`, regenerate the stdlib symbol atlas and SQLite FTS5 + vector hybrid KB against the newly built Stage 1 toolchain, and verify coach specs + paired brand-parity evaluation (`0` old-brand leakage).
4. **Stage 4 — Operations, Agent Orchestration & Local Bins (`--mode ops`)**
   - Rebrand `JayTeeSF/jayotee-ops`, provider scripts, local `~/bin` / `~/.local/bin` wrappers, and verification harnesses so all release gates target the new CLI and `brand.json`.
5. **Stage 5 — Fleet Applications (`--mode app`)**
   - Rebrand consumer applications (`jyt-package.json`, `jyt.lock.json`, source extensions, `pkg:` imports, Dockerfiles, and deploy scripts), re-lock dependencies against the Stage 2 registry, and run each app's compile + smoke tests.
6. **Stage 6 — Linux `amd64` Toolchain Container**
   - Build and verify the private `<new_toolchain_image>` container on Linux `amd64`, run native & app container smokes inside it, and publish privately (`visibility=private`).

---

## 3. Consolidated Lessons and Traps from Multi-Agent Cutovers

Every trap below was encountered and resolved across the five specialist lanes (core compiler, native UI/platform packages, coach/advisory KB, orchestration/control plane, and fleet container/deployment). Preserve every safeguard on future rebrands:

### Core Compiler, Bootstrap & Installation
- **Bootstrap seed ABI & `update-seed`**: After renaming runtime C symbols (`<old_short>_*` -> `<new_short>_*`) and rebuilding `stage1`/`stage2`/`stage3`, the committed `seed/` C files and `runtime/<new_short>_abi_id.h` must be refreshed via `./build/bootstrap update-seed` so fresh checkouts bootstrap cleanly with `fixpoint=verified`.
- **Self-contained slim `~/.jayotee` install (zero `build/` symlinks)**: Install the slim hermetic SDK (`clang_required=false`, bundled `opt`/`llc`/`lld` + prebuilt runtime archive + `include/`) directly into `~/<new_home_dir>` rather than symlinking into a mutable checkout `build/` directory. Purge stale old-brand binaries from `~/<old_home_dir>` and `PATH` so tools never silently invoke the previous brand.
- **No vendored packager binaries in packages**: Package repositories must not commit vendored copies of `bin/jyt-packager`; invoke the installed toolchain's `jayotee packager` so every package always uses the active brand's manifest and receipt format.

### Native Extensions & Multi-Platform UI Packages
- **Native C ABI headers & dynamic library rebuilds**: Rebranding text alone is insufficient for native packages. Every native extension must regenerate its ABI header (`jyt_native_abi.h`), recompile its runtime bundle (`jyt_runtime_bundle.c` / `libjyt_rt.a`), and rebuild its shared libraries (`.dylib` / `.so` / `.dll`) against the new symbol prefix.
- **iOS (`jyt_ios`)**: Verify Objective-C bridge symbols, simulator static archives, ASAN checks, biometric Keychain (`LAContext`), expiring pasteboard, and QR scanner bridges all link against the renamed runtime symbols.
- **Apple TV (`jyt_ios_tv`)**: Verify renamed PascalCase module exports (such as `JytTvEffects`) and AppleTVOS SDK checks after renaming `module <OldShortPascal>*`.
- **Windows (`jyt_windows`)**: Update the Win64 core bundle source (`jyt_win_core_bundle.c`), D3D11/HLSL/DirectWrite host sources, and cross-compile manifest/guides together.
- **Android (`jyt_android`)**: Update JNI/NDK test harnesses (`fake_ui.c` targeting `jyt_native_v2`), watch out for `set -o pipefail` SIGPIPE in shell pipelines, and verify host + NDK + APK specs cleanly.
- **Package install receipts & single-version `registry-v1.json`**: Delete stale `<old_install_receipt>` files (`.jyt-package-install.json` replaces the previous brand's receipt) and regenerate a clean, single-version canonical `registry-v1.json` so lockfiles never pull mixed-brand artifacts.

### Coach, Knowledge Base & Orchestration
- **Symlink-safe launcher scripts**: Wrapper scripts like `bin/jayotee-projection-gate` must resolve symlinks (`readlink` / realpath loop) before computing the repository root; otherwise invoking them through `~/.local/bin` breaks relative `brand.json` and model lookups.
- **Dynamic `brand.json` loading in providers**: Orchestration providers and control-plane tools should read `brand.json` dynamically rather than hardcoding CLI names or skill categories, keeping control-plane latency sub-millisecond across brand switches.
- **Regenerate KB & run paired parity evaluation**: After a core rebrand, rebuild the stdlib atlas and SQLite FTS5 + vector hybrid KB from the new `stdlib/` tree and run the paired brand-parity evaluation to assert `0` old-brand leakage.

### Fleet Applications, Containers & Hard Policy Invariants
- **Alpine runtime `libgcc` dependency**: Compiled binaries deployed into minimal Alpine Linux runtime images require `libgcc` (`libgcc_s.so.1` for compiler-rt / `__udivti3` helpers). Ensure runtime Docker stages install `libgcc` alongside minimal CA/TLS dependencies.
- **Container toolchain & `ENV` alignment**: Update all fleet `Dockerfile` base images (`ghcr.io/JayTeeSF/jayotee-toolchain`), compiler env vars (`JYT_LLVM_CC`), and stage0-free binary verification scripts together, then smoke-test every built `linux/amd64` image (`/health`, `/version`, core routes).
- **App-store version immutability**: A language rebrand MUST NEVER alter application release versions (`CFBundleShortVersionString`, `CFBundleVersion`, `versionName`, `versionCode`, `MARKETING_VERSION`, `CURRENT_PROJECT_VERSION`). `jayotee rebrand` automatically preserves lines containing those keys verbatim.
- **Private-repository & download visibility invariant**: Verify `isPrivate: true` on all private repositories and `visibility=private` on private OCI toolchain images before pushing. Never flip private repositories public or publish public compiler download bundles during a rebrand.

---

## 4. Verification and Double-Hop Repeatability Proof

After rebranding a repository from `old-brand.json` to `new-brand.json`, run the full verification checklist:

```sh
# 1. Zero old-brand ratchet (must report PASS 0/0/0/0)
sh test/gate_zero_brand.sh --forbid /path/to/old-brand.json --target .

# 2. Brand sync check across stdlib, C header, i18n locale, and all rendered docs
./bin/jayotee brand-sync --check --render-docs

# 3. Core repository hygiene & contract gates
sh test/gate_zero_legacy_brand.sh
sh test/gate_zero_pii.sh
ruby test/gate_license_boundary.rb
bash test/gate_cruft_ratchet.sh
sh test/gate_version_surface_agreement.sh

# 4. Self-hosting fixed-point verification
./build/bootstrap
```

### Double-Hop Sandbox Repeatability Proof (`Brand A -> Brand B -> Brand C`)

To prove the engine has zero hidden brand assumptions, run a two-hop rebrand in an isolated temporary clone (never in your live working checkout):

```sh
# Hop 1: Brand A -> Brand B
./bin/jayotee rebrand --from brand-a.json --to brand-b.json --mode core --target /tmp/sandbox-repo --apply
sh test/gate_zero_brand.sh --forbid brand-a.json --target /tmp/sandbox-repo

# Hop 2: Brand B -> Brand C (using the rebranded Brand B toolchain or engine)
./bin/jayotee rebrand --from brand-b.json --to brand-c.json --mode core --target /tmp/sandbox-repo --apply
sh test/gate_zero_brand.sh --forbid brand-a.json --target /tmp/sandbox-repo
sh test/gate_zero_brand.sh --forbid brand-b.json --target /tmp/sandbox-repo
```

Both `gate_zero_brand.sh` checks must return `PASS (0/0/0/0)`, proving complete, repeatable rebrandability across arbitrary brand hops.
