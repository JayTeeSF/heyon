# Publishing a Jayotee package

## Repository layout

```text
my_package/
  jyt-package.json
  README.md
  src/
    main.jyt
  specs/
    main_spec.jyt
```

A minimal manifest:

```json
{
  "manifest_version": 1,
  "name": "my_package",
  "version": "0.1.0",
  "description": "A useful Jayotee package",
  "modules": {
    "main": "src/main.jyt"
  },
  "files": [
    "README.md",
    "src/main.jyt"
  ],
  "dependencies": {}
}
```

Every importable module must be declared under `modules`, and every released file must be declared under `files`. Published versions are immutable: changing released source requires a new version.

## Verify and pack

```sh
jayotee package verify .
jayotee package pack . --out dist
```

The maintained command body is Jayotee; release distributions compile it with LLVM for the target environment. Packing uses `stdlib:Archive` deterministic ZIP bytes and emits canonical JSON release metadata with archive, manifest, and content SHA-256 values. Run it from a clean checkout. Commit the manifest and lockfile, but normally ignore `dist/`.

A published package names its public surface. `jayotee package pack` refuses any module listed under `modules` in the manifest that has no `exposes` line, and names the file and the module:

```jayotee
module MyPackage
  exposes greet

  fn greet(name)
    return "Hello, #{name}!"
  end
end
```

Names left out of `exposes` stay private to the package. Scripts and apps need no `exposes` line.

## Publish with GitHub CLI

```sh
git tag -a v0.1.0 -m "jayotee package v0.1.0"
git push origin main --tags

gh release create v0.1.0 \
  dist/my_package-0.1.0.zip \
  dist/my_package-0.1.0.release.json \
  --title "my_package 0.1.0" \
  --notes "Initial immutable Jayotee package release."
```

Consumers should use the release asset URL and hashes from the release JSON, never a branch-generated GitHub source archive.

## Local development

Develop against a sibling checkout, then pack and verify exactly what will ship. A package manager may copy a verified local source into `.jyt/packages`; the compiler must not silently import editable sibling files during locked builds.

## Installing and locking a release

```sh
jayotee package install \
  --release dist/my_package-0.1.0.release.json \
  --root .jyt/packages \
  --lock jyt.lock.json
```

Installation verifies the archive, exact manifest bytes, and canonical declared content before an atomic rename into the package cache. The lockfile is also replaced atomically. Compilers and the REPL verify the imported module against `.jyt-package-install.json` and require the package to be pinned in `jyt.lock.json`.

Use `jayotee package verify-install PATH` to audit an installed package. Package checksum, lockfile pinning, and `exposes` verification are always enforced (`HEY_PACKAGE_VERIFY=off` has been removed).

## Vendoring a Jayotee distribution

```sh
jayotee package vendor-dist --source dist/jayotee-VERSION-TARGET --dest vendor/jayotee/TARGET
```

The destination is assembled in a sibling staging directory and moved into place atomically after its required binaries are validated.


## Generated package cache and Git

Project-local installs belong under `.jyt/` and should not be committed. Keep
`jyt-package.json` and `jyt.lock.json`, but ignore generated cache trees with:

```gitignore
.jyt/
**/.jyt/
```

A repository that deliberately vendors immutable package payloads should place
them under a separately documented path such as `vendor/packages/`, not by
weakening the default `.jyt/` cache rule.

## Generate a complete package repository

Use the package-project generator instead of copying another package by hand:

```sh
jayotee package init my_package \
  --path "$HOME/dev/my_package" \
  --description "Reusable helpers for Jayotee applications"
```

The generated project includes code, specs, `VERSION`, `jyt-package.json`, all
required public documentation, an executable example, LLM/status files, and
self-documenting `bin/check`, `bin/package-zip`, `bin/publish`, `bin/release`, and
`bin/source-zip` controls.

Release and website policy deliberately lives in the independently versioned
`hey_packager` package. Install or clone it at `$HOME/dev/hey_packager`, or set
`HEY_PACKAGER_ROOT`/`HEY_PACKAGER`. Then:

```sh
cd "$HOME/dev/my_package"
bin/check
bin/package-zip --help
bin/package-zip
bin/publish --help
bin/publish
```

`bin/publish` defaults to `${HEY_PACKAGES_DIR:-$HOME/hey-packages}`, refuses to
replace an existing `NAME/VERSION`, copies the package docs beside the immutable
ZIP and release JSON, and commits only the new website directory. It never
pushes. Override the registry with `--registry-root`.

## Public module names

Treat each manifest `modules` key as a public import alias. For example,
`"main": "src/main.jyt"` is imported as:

```jayotee
import 'pkg:my_package/main'
```

The path remains package-private. Installed imports resolve the alias first and
then enforce the resolved file checksum and lockfile identity.
