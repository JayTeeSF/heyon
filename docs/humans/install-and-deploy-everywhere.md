# Install, Cross-Compile & Deploy Everywhere with Heyon

> Web edition (with inline SVG diagrams): https://www.heyon.dev/articles/heyon-guide-install-and-deploy.html
> Audited against Heyon **v0.1.7**.
>
> **Pre-release notice:** Public one-line installer downloads (`install.sh` / `install.ps1`) and prebuilt release archives are currently **held pending public release**. Until the public release goes live, install from a local source checkout (`./install.sh`) or an offline SDK directory (`--from-dir DIR`).

You want to ship a Command-Line Interface (CLI) tool, a web service, a desktop app, or a phone/TV app—without spending an afternoon installing 15 GB of Xcode, Visual Studio, Windows Subsystem for Linux (WSL), Clang, or Ruby first. This guide walks from a one-line install to deployed native software across four concrete tracks.

## 1. One-Line Zero-Dependency Install (macOS, Linux, Windows)

Everything Heyon needs—its self-hosted compiler, LLVM linkers (`ld.lld`, `lld-link`, `ld64.lld`), standard library, modular runtime, and Language Server Protocol (LSP) server—ships inside one ~97 MB bundle verified by Secure Hash Algorithm 256-bit (SHA-256) before extraction. Zero Clang, zero Xcode, zero Visual Studio, zero Ruby.

**macOS & Linux:**
```sh
curl -fsSL https://heyon.dev/install.sh | sh
```

**Windows (PowerShell 5.1+ or 7+, no WSL or Visual Studio):**
```powershell
irm https://heyon.dev/install.ps1 | iex
```

Both scripts install under `~/.hey` (macOS/Linux) or `%LOCALAPPDATA%\Heyon` (Windows), update `PATH`, and finish by running `heyon doctor`:

```text
$ heyon doctor
heyon toolchain status
version=0.1.7
host_os=Darwin
host_arch=arm64
default_product_compiler=selfhost-llvm->hir->mir->llvm
self_contained_sdk=complete
installed_targets=darwin-arm64
status=READY
```

Optional installer flags: `--prefix DIR` / `-Prefix DIR`, `--from-dir DIR` / `-FromDir DIR` (offline/CI), `--targets linux-x64,windows-x64` / `-Targets "..."`, `--runtime-only` / `-RuntimeOnly` (lightweight Mode 2 production runner + `stdlib/` without dev/IDE/cross-compile tools), and `--no-modify-path` / `-NoModifyPath`.

## 2. Your Everyday Local Dev Loop

| Task | Command | Plain-English job |
|---|---|---|
| Interactive compiled REPL | `heyon` or `heyon -i app.hey` | Explore expressions interactively (typing `heyon repl` points you to `heyon` / `heyon -i`) |
| Inline tests | `heyon test app.hey` / `heyon test app.heyx` | Run `spec '...' ... end` blocks right inside `.hey` or `.heyx` files |
| Format & auto-fix | `heyon fmt app.hey` / `heyon fix --check src/` | Auto-fix warnings, migrate legacy forms, and rename symbols (`heyon fix rename`) |
| Ownership & perf hints | `heyon explain [--ownership] [--regions] app.hey` | Inspect ownership, memory regions, and boxed-fallback tips |
| Editor LSP server | `heyon lsp` | JSON-RPC 2.0 stdio LSP for VS Code, Zed, and Neovim |

## 3. Cross-Compiling From One Machine

List available targets and add the target packs you need (one target per `heyon target add` call, SHA-256 verified):

```sh
heyon target list
heyon target add linux-x64
heyon target add linux-arm64
heyon target add windows-x64
heyon target add darwin-arm64
heyon target add android-arm64
```

### Host-to-Target Matrix

| Target | Output | From macOS | From Linux | From Windows | Note |
|---|---|---|---|---|---|
| `linux-x64` | ELF binary | works today | works today | works today | Zero `libssl-dev` needed at build time |
| `linux-arm64` | ELF binary | works today | works today | works today | ARM64 Linux servers & SBCs |
| `windows-x64` | `.exe` (PE/COFF) | works today | works today | works today | Native Windows TLS; zero MSVC |
| `darwin-arm64` / `darwin-x64` | Mach-O binary | works today | works today | works today | Public `.dmg` notarization uses Apple's `notarytool` on macOS |
| `android-arm64` | ARM64 `.so` / `.apk` | works today | works today | works today | 16 KB page-aligned JNI library, zero Gradle |
| `ios-arm64` / `tvos-arm64` | `.app` / `.ipa` | works today | macOS signing | macOS signing | Apple requires macOS for App Store `.ipa` signing; `.heyx` UI & logic `heyon test` runs on every laptop |

## 4. Track 1 — CLIs & System Tools

Save `mycli.hey` (tested live on `v0.1.0`):

```heyon
import 'stdlib:Cli'

spec 'greets with --times flag'
  expect stdout "Hello, Ada\nHello, Ada\n"
end

fn greet(name, times)
  let i = 0
  while i < times
    says "Hello, #{name}"
    set i = i + 1
  end
end

program
  let schema = Cli.schema('mycli [NAME]', 'Greet someone cleanly.', [
    Cli.option_with_short('times', 'n', 'int', 2, 'how many greetings')
  ])
  let checked = Cli.validate(Cli.current_with(schema), schema)
  let pos = Cli.validated_positionals(checked)
  let name = 'Ada'
  if pos.length > 0
    set name = pos[0]
  end
  greet(name, Cli.typed_flag(checked, 'times', 2))
end
```

Test and build standalone binaries for every desktop OS (zero runtime installer):

```sh
heyon test mycli.hey
heyon build --release mycli.hey -o dist/mycli
heyon build --release --target linux-x64 mycli.hey -o dist/mycli-linux-x64
heyon build --release --target darwin-arm64 mycli.hey -o dist/mycli-mac-arm64
heyon build --release --target windows-x64 mycli.hey -o dist/mycli-windows-x64.exe
```

Measured on `v0.1.0` (macOS Apple Silicon): a minimal 3-line `hello.hey` compiles to **74,552 bytes (~74 KB)** linking only `libSystem.B.dylib`; `mycli.hey` with `stdlib:Cli` compiles to **581,864 bytes (~568 KB)**.

## 5. Track 2 — Web Apps & APIs (`Web.serve` / `hey_web` + `.ehey`)

```heyon
import 'stdlib:Web'

fn health(request)
  return Web.json({ok: true})
end

fn hello(request)
  return Web.text('Hello, ' + request.params.name + "\n")
end

fn make_routes()
  return Web.routes([
    Web.get('/health', health),
    Web.get('/hello/:name', hello)
  ])
end

program
  let routes = make_routes()
  says 'listening on http://0.0.0.0:8080'
  let _ = Web.serve(routes, {host: '0.0.0.0', port: 8080, workers: 4})
end
```

Test routes without opening a socket using `Web.dispatch(make_routes(), {method: 'GET', path: '/health'})`. Add `hey_web` when you want ahead-of-time compiled `.ehey` HTML templates, SQLite, and background `Jobs`.

Cross-compile straight from a Mac or Windows laptop to Linux:

```sh
heyon build --release --target linux-x64 server.hey -o dist/server
```

Deploy either directly as 1 binary under `systemd` (`ExecStart=/usr/local/bin/my-api`) or inside a tiny `< 15 MB` container:

```dockerfile
FROM alpine:3.23
COPY dist/server /app/server
EXPOSE 8080
ENTRYPOINT ["/app/server"]
```

### Production Deploy Modes: Choose Compiled Binary vs. Inspectable Source

Heyon supports **two first-class production deployment modes** side-by-side—pick whichever fits your security, operations, and iteration model:

| Dimension | Mode 1 — Compiled Binary Only | Mode 2 — Inspectable / Editable Source |
|---|---|---|
| **What lands on the server** | Single native executable (with static assets baked in via `embed_text` / `embed_bytes`) | Lightweight Heyon runner (`install.sh --runtime-only` / `install.ps1 -RuntimeOnly`) + your `.hey` source tree |
| **Source code on server** | **Zero `.hey` source** (IP-protected, immutable artifact) | **Full `.hey` source** (SSH in, read/inspect/hot-edit directly) |
| **Toolchain / SDK on server** | **Zero compiler, zero SDK, zero `stdlib/`** | Lightweight runner + `stdlib/` only (dev LSP, REPL, formatter, auditor, packager, and cross-compile targets omitted) |
| **Build / deploy command** | `heyon build --release --target linux-x64 server.hey -o dist/server` | `curl -fsSL https://heyon.dev/install.sh \| sh -s -- --runtime-only` then `heyon run server.hey` (or `heyon server.hey`) |
| **Restart speed after edit** | Rebuild & ship new binary | Fast cached native restart (content-addressed run cache recompiles only changed files) |
| **Best for** | Hardened containers, edge appliances, commercial/closed-source services, minimal attack surface | Internal ops services, live-debuggable appliances, scripts & admin tools where SSH inspection/edits matter |

**Mode 1 example (single binary with embedded assets):**
```heyon
import 'stdlib:Web'

const INDEX_HTML = embed_text('./public/index.html')

fn home(request)
  return Web.html(INDEX_HTML)
end
```
```sh
heyon build --release --target linux-x64 server.hey -o dist/server
scp dist/server prod:/usr/local/bin/my-api
```

**Mode 2 example (inspectable `.hey` source on production server):**
```sh
# One-time server setup (macOS/Linux; use install.ps1 -RuntimeOnly on Windows)
curl -fsSL https://heyon.dev/install.sh | sh -s -- --runtime-only --prefix /opt/heyon

# Deploy readable .hey source tree and run with cached native execution
rsync -az ./src/ prod:/srv/myapp/
ssh prod '/opt/heyon/bin/heyon run /srv/myapp/server.hey'
```

## 6. Track 3 — Desktop GUI Apps (macOS, Windows, Linux via `hey_native` `.heyx`)

Write `.heyx` screens once—Heyon compiles `.heyx` natively with 1:1 line numbers so `heyon test counter.heyx` verifies clicks and state transitions on any laptop without Xcode, Wine, or a VM:

```heyon
import 'pkg:hey_native/app'
import 'pkg:hey_native/ui'

module CounterApp
  exposes init, update, render, spec

  fn init(env) return {count: 0, step: 1} end

  fn update(state, msg)
    if msg.action == 'inc'
      return {...state, count: state.count + state.step}
    elsif msg.action == 'set_step'
      return {...state, step: msg.value}
    elsif msg.action == 'reset'
      return {...state, count: 0}
    end
    return state
  end

  fn render(state)
    return (
      <Screen padding={20} gap={12}>
        <Heading>Clicks: {state.count}</Heading>
        <Row gap={8}>
          <Button variant="primary" on_press="inc" test_id="btn-inc">Add +{state.step}</Button>
          <Button variant="secondary" on_press="reset" test_id="btn-reset">Reset</Button>
        </Row>
      </Screen>
    )
  end

  fn spec()
    return {title: 'Counter', init: CounterApp.init, update: CounterApp.update, render: CounterApp.render}
  end
end
```

Package per desktop OS:
- **macOS (`.app` / `.dmg`) — works today:** `heyon-mac-app.sh --source counter.heyx --name Counter --bundle-id com.example.counter --renderer gpu --out dist/mac` (supports `--renderer widgets` for AppKit or `--renderer gpu` for pure-Heyon Metal), then wrap with `hdiutil create ... dist/Counter.dmg`.
- **Windows (`.exe` / installer) — works today:** configure `heyon-windows-app.json` (`"kind": "native"`, `"source": "counter.heyx"`) and run `heyon-windows-app check ./my-windows-app`.
- **Linux (native binary / `.AppImage` / `.deb`) — partly works:** `heyon-linux-app.sh --source counter.heyx --name counter --out dist/linux` (GTK3/software renderer; Vulkan/Wayland GPU mode is proposed).

## 7. Track 4 — Mobile & TV GUI Apps (Android, Android TV, iOS, Apple TV)

Use `<ChipBar>`, `<Shelf>`, `<Card>`, and `<QRCode>` for touch phones and living-room D-pad / Siri Remote focus navigation, test every state transition on any laptop with `heyon test tv_queue.heyx`, and package:

- **Android & Android TV (`.apk` / `.aab`) from macOS, Linux, or Windows — works today (zero Gradle):**
  ```sh
  heyon-android-native-app.sh --source tv_queue.heyx --package-id com.example.upnext \
    --label "Up Next" --out dist/android \
    --keystore release.jks --keystore-pass "$KS_PASS" --key-alias upload
  ```
- **iOS & Apple TV (`.ipa` / TestFlight / App Store) on macOS — macOS signing required by Apple:**
  ```sh
  heyon-ios-native-app.sh --source tv_queue.heyx --name UpNext --bundle-id com.example.upnext --out dist/ios --launch
  heyon-ios-tv-native-app.sh --source tv_queue.heyx --name UpNextTV --bundle-id com.example.upnext.tv --out dist/tvos --launch
  ```
  Add `--sdk iphoneos` / `--sdk appletvos`, `--profile ...`, and `--ipa ...` for TestFlight and App Store uploads.
