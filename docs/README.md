# JAyoTee documentation

JAyoTee documentation is split by purpose rather than by release history.

- [`docs/developers`](developers/README.md) teaches people writing JAyoTee programs.
- [`docs/humans`](humans/documentation-organization.md) records stable language, compiler, runtime, verification, and maintenance design.
- [Under the hood: every compiler & runtime concept](UNDER-THE-HOOD-COMPILER-CONCEPTS.md) explains every compiler and runtime idea JAyoTee relies on in plain English, with diagrams, source locations, and primary papers.

The public site at `https://jayotee.org/docs/` is generated from the curated catalog in [`docs/public-docs.tsv`](public-docs.tsv). That catalog intentionally excludes agent prompts, alpha archaeology, stale migration reports, and application-specific scratch notes.

## Publish the public site

```sh
./bin/jayotee docs publish
```

The command renders into a sibling staging directory, validates the generated site, and replaces the destination only after generation succeeds. Its default destination is:

```text
${JYT_DOCS_OUT:-$HOME/jayotee_docs}
```

Override it when needed:

```sh
./bin/jayotee docs publish --out build/jayotee-docs-preview --jobs 4
```

Low-level rendering remains available:

```sh
./bin/jayotee doc-site --source . --out build/public-docs --kind public
./bin/jayotee doc-site --source . --out build/developer-docs --kind developers
./bin/jayotee doc-site --source . --out build/human-docs --kind humans
./bin/jayotee doc-site --source . --out build/all-internal-docs --kind all
```

`--kind public` is the publication surface. `--kind all` is an internal audit view and includes operational material that should not be deployed as the language manual.

## Contract versus implementation status

Most public pages describe the settled language contract rather than transient alpha implementation details. During the frontend transition the generator adds one visible banner linking to [Implementation status](developers/implementation-status.md). When the new frontend becomes authoritative, one status record can remove that banner without rewriting the language guide.
