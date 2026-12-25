# Static browser playground and learning portal

Heyon publishes the Tour of Heyon as a static HTML/CSS/JavaScript application. It is generated as part of the ordinary documentation site, so it can be committed directly to `static hosting` and served by GitHub Pages without an API server.

## Publish with the documentation site

```sh
./bin/heyon docs publish
```

The command writes the interactive site under:

```text
${HEY_DOCS_OUT:-$HOME/heyon_docs}/learn/
```

The generated pages use relative asset paths and remain valid below `https://heyon.dev/docs/`.

## Run without a server

Open the generated `learn/index.html`, or publish the documentation tree normally. The application needs only:

- `learn/index.html`;
- `learn/assets/style.css`;
- `learn/assets/app.js`;
- `learn/assets/hey-browser.js`;
- `learn/catalog.json`;
- the service worker and web manifest.

There is no `/api/run` endpoint and no `./bin/heyon learn serve` command.

## Browser backend

The browser backend is a constrained Heyon-to-JavaScript transpiler and runtime. Execution occurs in a Web Worker:

```text
Heyon editor source
  -> browser-safe parser/transpiler
  -> generated JavaScript
  -> isolated Web Worker runtime
  -> bounded output returned to the page
```

It supports the complete maintained eight-lesson Tour surface:

- immutable arrays and objects, including spread updates;
- functions and first-class callable values;
- isolated actors with private state, `send`, and `join`;
- stateless workers and bounded pools;
- Jobs, receipts, and results;
- bounded streams with ordered collection;
- virtual in-memory files, handles, and Result values;
- route values and pure web dispatch.

This is deliberately not the native compiler pretending to be available on a static host. Browser support is an explicit secondary output backend with parity fixtures against the ordinary Tour programs. Native Heyon remains the performance and deployment north star.

## Inspect generated Tour assets

`./bin/heyon learn verify` compiles and checks the eight canonical Tour lessons against the browser Web Worker runtime (`learning/portal/assets/hey-browser.js`), ensuring stdout parity with native `./bin/heyon` execution.

## Safety boundary

The browser runtime has no host filesystem, process, socket, package, environment, or native-library access. The Tour's file examples use an in-memory virtual filesystem. Execution has a source limit, output limit, and Web Worker deadline; a timed-out worker is terminated.

This protects the page from accidental infinite work. It is not a claim that arbitrary untrusted JavaScript can be made harmless inside the same origin, so the backend exposes only generated code and its closed runtime API.

## Verification

```sh
./bin/heyon learn verify
node test/browser_learning_runtime_test.js .

test/regression_learning_portal_product_lane.sh
test/regression_learning_portal.sh

./bin/heyon test specs/language/1020_browser_playground_profile.hey
./bin/heyon test specs/language/1021_integrated_learning_portal.hey
./bin/heyon test specs/compiler/997_browser_learning_portal_product_contract.hey
```

The runtime test executes all eight canonical Tour source files and compares exact stdout with the native Tour receipts. The documentation regression generates a complete static site and rejects server endpoints, absolute asset paths, or omitted browser assets.
