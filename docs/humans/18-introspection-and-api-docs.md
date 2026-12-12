# Introspection and API documentation

## One public docs module

`stdlib:Docs` owns the public documentation capabilities:

- API metadata lookup and symbol lists;
- curated user-page selection;
- Markdown/EHY rendering;
- static-site planning and generation.

`tools/jyt_docs.jyt` is the Jayotee implementation command layered on `stdlib:Docs`. It is not a second stdlib. The generated directory commonly named `${HEY_DOCS_OUT:-$HOME/hey_docs}` is only website output.

The former `stdlib/hey_docs.jyt` catalog was merged into `stdlib/Docs.jyt` and deleted.


## Documentation kinds

The same `stdlib:Docs` catalog classifies Markdown as `user`, `developer`, or `agent` documentation. `all` renders every class together. The CLI also accepts the explicit aliases `user-docs`, `developer-docs`, `agent-docs`, and `all-docs`.

```sh
./bin/jayotee doc-site --source . --out build/user-docs --kind user
./bin/jayotee doc-site --source . --out build/developer-docs --kind developer-docs
./bin/jayotee doc-site --source . --out build/agent-docs --kind agent-docs
./bin/jayotee doc-site --source . --out build/all-docs --kind all
```

This is classification and rendering within one public module—not a return of `stdlib:hey_docs`.

## User-facing surfaces

```sh
./bin/jayotee doc Net.listen_loopback
./bin/heyc --describe Packages.manifest
./bin/jayotee doc-site --source . --out build/site --jobs 8
```

All surfaces should consume the same metadata. Adding a symbol to a private formatter table instead of `stdlib:Docs` recreates the split and is not acceptable.

## Current metadata strategy

Until parser-level doc annotations are mature, explicit Jayotee values in `stdlib/Docs.jyt` provide signatures, arguments, return shapes, and fields. Future source-near annotations should compile into this same catalog contract rather than introduce another public documentation subsystem.

## Next steps

- Route REPL `help/describe/docs` through the same catalog.
- Generate shape-aware API pages from compiler metadata.
- Move metadata source-near while preserving `stdlib:Docs` as the public query/generation API.
- Make native-C, self-hosted-C, and LLVM docs lowering consume the shared semantic capability registry.
