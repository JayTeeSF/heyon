# Authoring a third-party JAyoTee package

This page shows the current package shape for a small third-party package. It is intentionally file-first and cache-first: package metadata is ordinary JAyoTee data, modules are copied into a local cache, and trust is enforced with SHA-256 checksums before install.

## Suggested layout

```text
flashcards_tools/
  src/
    flashcards/main.jyt
    flashcards/format.jyt
  docs/
    README.md
  tests/
    format_spec.jyt
```

The package source path points at the directory containing the module files named in the manifest. Nested module names map to nested `.jyt` files.

## Manifest, lock, and verified local install

```jayotee
import 'stdlib:Packages'
import 'stdlib:Result'

program
  let manifest = Packages.manifest('flashcards_tools', '0.1.0', ['flashcards/main', 'flashcards/format'])
  let dep = Packages.dependency('stdlib/http', '=0.99.114a')
  let package = Packages.add_dependency(manifest, dep)
  let source = Packages.file_source('src', ['flashcards/main', 'flashcards/format'])
  let trusted = Result.value(Packages.trust_source(source, package))
  let lock = Packages.lockfile(package, [Packages.lock_dependency(dep, '0.99.114a', Packages.sha256('known-dependency-digest'))])
  let installed = Packages.install_verified_local('build/pkg-cache', package, trusted, lock)
  says Result.ok?(installed)
end
```

Use `Packages.install_verified_local` for local development whenever you want the same trust boundary as a fetched package. It recomputes the SHA-256 digest over the declared source modules and rejects untrusted or mismatched sources before copying files into the cache.

## File and remote fetch primitives

For package archives or registry responses, fetch the bytes first, verify SHA-256, then install the unpacked source directory.

```jayotee
import 'stdlib:Packages'
import 'stdlib:Crypto'
import 'stdlib:Result'

program
  let expected = Packages.sha256(Crypto.sha256_text('abc'))
  let local = Packages.fetch_file('fixtures/pkg.txt', 'build/pkg.txt', expected)
  says Result.ok?(local)

  let remote = Packages.remote_source('http://Packages.example.test/flashcards_tools-0.1.0.zip', ['flashcards/main'])
  says remote.transport
  # Packages.fetch_remote(remote.url, 'build/flashcards_tools.zip', expected)
end
```

`stdlib:Http` now has certificate-validating HTTPS, but `Packages.fetch_remote` remains a buffered text-oriented helper. Package archives should continue through the explicit external binary-download boundary until a bounded byte-preserving streaming download-to-file API performs temporary staging, digest verification, and atomic publication.


## Dependency isolation and import scope

Modules remain namespaces. Package isolation is a tooling/manifest contract layered on top of modules rather than a new object system. Use top-level imports for app-owned modules; use package manifests, locks, cache paths, and scoped namespaces for third-party code. A locked dependency resolves inside its own versioned namespace, so the app and two packages can depend on different versions without stomping each other.

```jayotee
import 'stdlib:Packages'

program
  let app = Packages.manifest('cards', '1.0.0', ['main'])
  let dep = Packages.dependency('shared-tools', '=2.1.0')
  let locked = Packages.lock_dependency(dep, '2.1.0', Packages.sha256('digest'))
  let scope = Packages.dependency_scope(app, locked)
  says Packages.namespace(app)
  says Packages.scoped_module(app, 'main')
  says Packages.scoped_import_path('pkg-cache', app, 'main')
  says scope.dependency_namespace
end
```

This is the current answer to “imports inside a module/package”: they are private implementation imports for that owner scope. Public app imports stay above the module/program. Future import-generation tooling should write cache paths and canonical symbols from the lockfile instead of consulting the app's dependency versions.

## Import aliases

Aliases are metadata today, pinned so tooling can generate readable imports later without inventing a new shape.

```jayotee
import 'stdlib:Packages'

program
  let alias = Packages.import_alias('flashcards/main', 'cards')
  says alias.alias + '/' + alias.module
end
```

## Semver ranges and generated docs

Use semver records for tooling decisions instead of comparing version strings by hand. `Packages.caret_range(...)` and `Packages.range_requirement(...)` let a registry choose the newest compatible package, while `Packages.docs_markdown(...)` gives package authors a generated README starting point.

```jayotee
import 'stdlib:Packages'
import 'stdlib:Result'

program
  let parsed = Result.value(Packages.parse_semver('1.4.0'))
  let range = Packages.caret_range(parsed)
  let dep = Packages.dependency('flashcards_tools', Packages.range_requirement(range))
  let registry = Packages.registry([
    Packages.manifest('flashcards_tools', '1.3.0', ['flashcards/main']),
    Packages.manifest('flashcards_tools', '1.4.0', ['flashcards/main'])
  ])
  let selected = Result.value(Packages.resolve_best(registry, dep))
  let docs = Packages.docs_markdown(selected, [Packages.module_doc('flashcards/main', 'Reusable flashcard helpers.')])
  says Packages.id(selected)
  says docs
end
```

## Project scaffolding versus publication policy

`stdlib:Packages` describes package identity, locks, integrity, installation,
and the generic authoring scaffold. `jayotee package init` is CLI porcelain that
writes a complete repository from that contract.

```sh
jayotee package init flashcards_tools --path "$HOME/dev/flashcards_tools"
```

The generator does not embed a website or registry. Its release wrappers call
`hey_packager`, an external package responsible for documentation policy,
checksums, source handoffs, and immutable registry publication. This keeps
`${HEY_PACKAGES_DIR:-$HOME/hey-packages}` out of the language runtime and standard
library while preserving one consistent workflow for the current package site.
