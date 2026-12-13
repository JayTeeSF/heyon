# Installing JAyoTee

JAyoTee ships one source installer for macOS and the major Linux package-manager
families. It detects the host, installs missing C/LLVM/OpenSSL prerequisites
when authorized, builds the source checkout, installs stable command links, and
configures centralized per-user caches.

## User installation

From a JAyoTee source checkout:

```sh
./install.sh
```

For unattended prerequisite installation and a parallel build:

```sh
./install.sh --yes --jobs 12
```

The default user installation creates a native `jayotee` command link in `~/bin`
when that existing directory is already in `PATH`; otherwise it uses
`~/.local/bin`. The link targets the built cache dispatcher, not the shell
command router.
The installer writes `~/.config/hey/env.sh` (or `$XDG_CONFIG_HOME/hey/env.sh`)
and adds one source line to the active Bash, Zsh, or POSIX shell profile.

The configured values include:

```text
HEY_ROOT
HEY_STDLIB_PATH
HEY_COMPILER_BUILD_DIR
HEY_CACHE_HOME
HEY_PARSER_CACHE_DIR
HEY_RUN_CACHE_DIR
HEY_SOURCE_INDEX_CACHE_DIR
HEY_RUNTIME_OBJECT_CACHE_DIR
```

Use `--no-profile` when another environment manager owns shell startup.


To use a source checkout without any command links:

```sh
./install.sh --no-links
```

That environment places `$HEY_ROOT/build` before `$HEY_ROOT/bin`, so
`#!/usr/bin/env jayotee` resolves directly to the native cache dispatcher while
compiler and maintenance commands remain available from the checkout.

## Host detection

The source installer recognizes:

- macOS with Apple Command Line Tools and Homebrew;
- Debian/Ubuntu-family systems through `apt-get`;
- Fedora/RHEL-family systems through `dnf` or `yum`;
- Arch-family systems through `pacman`;
- openSUSE-family systems through `zypper`;
- Alpine Linux through `apk`.

The installer never downloads or pipes a remote installer into a shell. On
macOS it asks the user to install Homebrew when LLVM/OpenSSL are unavailable.
Use `--no-packages` to prohibit package-manager changes.

## Centralized caches

JAyoTee does not create `.jyt/` in each project by default. Cache locations follow
host conventions:

- macOS: `~/Library/Caches/JAyoTee`;
- Linux: `${XDG_CACHE_HOME:-~/.cache}/hey`;
- Windows runtime convention: `%LOCALAPPDATA%/JAyoTee/Cache`.

Inspect them with:

```sh
jayotee cache path
```

Remove unused entries older than 30 days:

```sh
jayotee cache gc
```

Choose another age or clear everything:

```sh
jayotee cache gc --days 7
jayotee cache gc --all
```

A warm script invocation validates compact file metadata in the native cache
dispatcher and immediately replaces that process with the cached LLVM
executable. It boots the full JAyoTee-authored launcher and reparses/rehashes the
source graph only after an entry file, import, compiler input, or artifact changes.

## System command links

Administrators may install command links in `/usr/local/bin`:

```sh
./install.sh --system --yes
```

The source checkout remains the SDK root. Released target archives retain their
versioned, relocatable `install.sh` and `uninstall.sh` workflow.
