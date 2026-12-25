# Packages tutorial (`stdlib:Packages`)

`stdlib:Packages` provides package data contracts and reusable package helpers.
The `heyon package` command owns project graph orchestration. Generic schema,
canonical JSON, hashing, HTTP/TLS, archive, filesystem, and process facilities
remain in their owning modules.

```heyon
import 'stdlib:Packages'
```

## Project consumer commands

```sh
heyon package ensure --project . --update-lock
heyon package ensure --project . --locked
heyon package verify --project .
heyon package audit --project .
heyon package commands --project .
```

- `--update-lock` resolves the complete graph and atomically publishes the new
  package tree plus lock.
- `--locked` restores exact archive sources/hashes from the lock without
  consulting registry metadata or modifying lock bytes.
- `verify` is offline and checks project identity, graph closure, installation
  shape, metadata, and every file hash.
- `audit` performs all verification and then reacquires registry/release/archive
  evidence, including same-version immutability.
- `commands` lists lock-bound package CLI extensions; top-level dispatch verifies
  the installation before execution.

## Describe package data

```heyon
let manifest = Packages.manifest('hello_package', '0.1.0', ['main'])
says manifest.name
says manifest.version
```

## Check the integrity layers

```heyon
let roles = Packages.checksum_roles()
says roles.archive_sha256
says roles.manifest_sha256
says roles.content_sha256
```

- `archive_sha256` verifies downloaded ZIP bytes.
- `manifest_sha256` verifies the exact package manifest.
- `content_sha256` verifies canonical declared paths and bytes.
- per-file hashes verify each installed payload.

The project lock also binds release source/hash, archive source/hash, module and
command maps, dependencies, direct/transitive status, and graph counts.

## Validate registry and project data

`stdlib:Packages` exposes reusable schemas backed by `stdlib:Schema`:

```heyon
let registry_result = Packages.validate_registry_index(registry_json)
let project_result = Packages.validate_project_manifest(project_json)

if !registry_result.ok
  says registry_result.value.to_json
end
```

Validation errors contain JSON-like paths, codes, expected/actual values, and
messages. Registry policy is not embedded in the schema; it validates the
registry-neutral v1 data shape.

## Inspect core ownership

```heyon
let plan = Packages.manager_rehome_plan()
says plan.current_language
says plan.python_removed
says plan.missing
```

The maintained plan reports zero missing generic capabilities: graph resolution,
registry index, locked restore, installed-tree audit, command registration,
schema validation, structured process execution, templates, target discovery,
and bounded HTTPS byte transport are available.

## Low-level release/install commands

Package authoring and diagnostic workflows may still use the lower-level generic
commands:

```sh
heyon package verify PATH
heyon package pack PATH --out DIR
heyon package install --release FILE --archive FILE --root DIR --lock FILE
heyon package verify-install INSTALLED_PACKAGE_DIR
```

Project applications should prefer `ensure`, `verify`, and `audit` so the whole
graph is transactional.

## Cache and Git

Keep `hey-package.json` and `hey.lock.json`. Ignore generated installs:

```gitignore
.hey/
**/.hey/
```

A deliberately vendored immutable payload belongs under a separately documented
path such as `vendor/packages/`, not in the default cache.
