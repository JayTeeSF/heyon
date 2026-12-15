#!/bin/sh
# Heyon Programming Language one-line installer for macOS and Linux.
# Usage:
#   curl -fsSL https://heyon.dev/install.sh | sh
#   sh install.sh [--version VER] [--prefix DIR] [--from-dir DIR] [--targets CSV] [--runtime-only] [--no-alias] [--no-modify-path]

set -eu

HEYON_DEFAULT_VERSION="0.1.7"
HEYON_DEFAULT_BASE_URL="https://github.com/JayTeeSF/heyon/releases/download"

usage() {
  cat <<'EOF'
Heyon Language Installer (macOS & Linux)

Usage:
  install.sh [OPTIONS]

Options:
  --version VER       Heyon version to install (default: 0.1.7)
  --prefix DIR        Installation root (default: ~/.heyon)
  --from-dir DIR      Install from a local release directory (offline/CI mode)
  --base-url URL      Release download base URL
  --targets CSV       Comma-separated extra cross-compile targets to install
  --runtime-only      Install only the lightweight Heyon runner + stdlib (Mode 2 deploy)
  --no-alias          Do not install the short native `hey` symlink
  --no-modify-path    Do not modify shell rc files (~/.zshrc, ~/.bashrc, ~/.profile)
  -h, --help          Show this help message
EOF
}

say() {
  printf 'heyon-install: %s\n' "$*"
}

die() {
  printf 'heyon-install: error: %s\n' "$*" >&2
  exit 1
}

detect_target() {
  os=$(uname -s 2>/dev/null || echo unknown)
  arch=$(uname -m 2>/dev/null || echo unknown)
  case "$os" in
    Darwin)
      case "$arch" in
        arm64|aarch64) echo "darwin-arm64" ;;
        x86_64|amd64)  echo "darwin-x64" ;;
        *) die "unsupported macOS architecture: $arch" ;;
      esac
      ;;
    Linux)
      case "$arch" in
        x86_64|amd64)  echo "linux-x64" ;;
        arm64|aarch64) echo "linux-arm64" ;;
        *) die "unsupported Linux architecture: $arch" ;;
      esac
      ;;
    *)
      die "unsupported operating system: $os (use install.ps1 on Windows)"
      ;;
  esac
}

download_file() {
  url=$1
  dest=$2
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL --retry 3 -o "$dest" "$url"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "$dest" "$url"
  else
    die "neither curl nor wget is available for downloading $url"
  fi
}

sha256_file() {
  file=$1
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$file" | awk '{print tolower($1)}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$file" | awk '{print tolower($1)}'
  else
    die "SHA-256 tool unavailable (need sha256sum or shasum)"
  fi
}

lookup_expected_sha256() {
  sums_file=$1
  artifact_name=$2
  awk -v target="$artifact_name" '
    {
      hash = tolower($1)
      name = $2
      sub(/^\*/, "", name)
      sub(/^\.\//, "", name)
      if (name == target) {
        print hash
        exit 0
      }
    }
  ' "$sums_file"
}

atomic_symlink() {
  target_path=$1
  link_path=$2
  link_dir=$(dirname "$link_path")
  mkdir -p "$link_dir"
  tmp_link="${link_path}.tmp.$$"
  rm -f "$tmp_link"
  ln -s "$target_path" "$tmp_link"
  mv -f "$tmp_link" "$link_path"
}

existing_non_heyon_hey() {
  prefix_bin=$1
  found=$(command -v hey 2>/dev/null || true)
  [ -n "$found" ] || return 1
  case "$found" in
    "$prefix_bin/hey"|*/.heyon/bin/hey|*/.hey/bin/hey) return 1 ;;
  esac
  if [ -L "$found" ]; then
    tgt=$(readlink "$found" 2>/dev/null || true)
    case "$tgt" in
      *heyon*|*hey-lang*) return 1 ;;
    esac
  fi
  printf '%s\n' "$found"
  return 0
}

detect_shell_rc() {
  home_dir=$1
  user_shell=${SHELL:-}
  case "$user_shell" in
    */zsh)
      printf '%s\n' "$home_dir/.zshrc"
      ;;
    */bash)
      if [ "$(uname -s 2>/dev/null || echo '')" = "Darwin" ] && [ -f "$home_dir/.bash_profile" ]; then
        printf '%s\n' "$home_dir/.bash_profile"
      else
        printf '%s\n' "$home_dir/.bashrc"
      fi
      ;;
    *)
      printf '%s\n' "$home_dir/.profile"
      ;;
  esac
}

update_shell_path() {
  prefix_bin=$1
  rc_file=$(detect_shell_rc "$HOME")
  mkdir -p "$(dirname "$rc_file")"
  touch "$rc_file"
  if grep -F "$prefix_bin" "$rc_file" >/dev/null 2>&1; then
    say "PATH already configured in $rc_file"
    return 0
  fi
  {
    printf '\n# Heyon programming language\n'
    printf 'export PATH="%s:$PATH"\n' "$prefix_bin"
  } >> "$rc_file"
  say "added $prefix_bin to PATH in $rc_file"
}

main() {
  version=""
  prefix="${HOME:-.}/.heyon"
  from_dir=""
  base_url="$HEYON_DEFAULT_BASE_URL"
  targets_csv=""
  runtime_only=0
  install_alias=1
  modify_path=1

  while [ "$#" -gt 0 ]; do
    case "$1" in
      --version)
        [ "$#" -ge 2 ] || die "--version requires a value"
        version=$2
        shift 2
        ;;
      --version=*)
        version=${1#--version=}
        shift
        ;;
      --prefix)
        [ "$#" -ge 2 ] || die "--prefix requires a value"
        prefix=$2
        shift 2
        ;;
      --prefix=*)
        prefix=${1#--prefix=}
        shift
        ;;
      --from-dir)
        [ "$#" -ge 2 ] || die "--from-dir requires a value"
        from_dir=$2
        shift 2
        ;;
      --from-dir=*)
        from_dir=${1#--from-dir=}
        shift
        ;;
      --base-url)
        [ "$#" -ge 2 ] || die "--base-url requires a value"
        base_url=$2
        shift 2
        ;;
      --base-url=*)
        base_url=${1#--base-url=}
        shift
        ;;
      --targets)
        [ "$#" -ge 2 ] || die "--targets requires a value"
        targets_csv=$2
        shift 2
        ;;
      --targets=*)
        targets_csv=${1#--targets=}
        shift
        ;;
      --runtime-only)
        runtime_only=1
        shift
        ;;
      --no-alias)
        install_alias=0
        shift
        ;;
      --no-modify-path)
        modify_path=0
        shift
        ;;
      -h|--help)
        usage
        exit 0
        ;;
      *)
        die "unknown option: $1 (try --help)"
        ;;
    esac
  done

  target=$(detect_target)
  if [ "$runtime_only" -eq 1 ] && [ -n "$targets_csv" ]; then
    die "--targets cannot be combined with --runtime-only"
  fi

  archive_prefix="heyon"
  if [ -z "$version" ]; then
    if [ -n "$from_dir" ]; then
      matched=""
      for cand in "$from_dir"/heyon-*-"${target}"-slim.tar.gz "$from_dir"/heyon-*-"${target}".tar.gz "$from_dir"/hey-*-"${target}".tar.gz; do
        if [ -f "$cand" ]; then
          matched=$(basename "$cand")
          break
        fi
      done
      if [ -n "$matched" ]; then
        case "$matched" in
          hey-*) archive_prefix="hey"; tmp_v=${matched#hey-} ;;
          *)     archive_prefix="heyon"; tmp_v=${matched#heyon-} ;;
        esac
        tmp_v=${tmp_v%-"${target}"-slim.tar.gz}
        version=${tmp_v%-"${target}".tar.gz}
      else
        version="$HEYON_DEFAULT_VERSION"
      fi
    else
      version="$HEYON_DEFAULT_VERSION"
    fi
  fi

  archive_name="${archive_prefix}-${version}-${target}.tar.gz"
  if [ -n "$from_dir" ]; then
    if [ -f "$from_dir/heyon-${version}-${target}-slim.tar.gz" ]; then
      archive_name="heyon-${version}-${target}-slim.tar.gz"
      archive_prefix="heyon"
    elif [ -f "$from_dir/heyon-${version}-${target}.tar.gz" ]; then
      archive_name="heyon-${version}-${target}.tar.gz"
      archive_prefix="heyon"
    elif [ -f "$from_dir/hey-${version}-${target}.tar.gz" ]; then
      archive_name="hey-${version}-${target}.tar.gz"
      archive_prefix="hey"
    fi
  fi

  tmp_dir=$(mktemp -d "${TMPDIR:-/tmp}/heyon-install.XXXXXX")
  trap 'rm -rf "$tmp_dir"' EXIT HUP INT TERM

  archive_file="$tmp_dir/$archive_name"
  sums_file="$tmp_dir/SHA256SUMS"

  say "installing Heyon v${version} (${target}) into ${prefix}"

  if [ -n "$from_dir" ]; then
    [ -d "$from_dir" ] || die "--from-dir does not exist: $from_dir"
    [ -f "$from_dir/$archive_name" ] || die "archive not found in --from-dir: $from_dir/$archive_name"
    [ -f "$from_dir/SHA256SUMS" ] || die "SHA256SUMS not found in --from-dir: $from_dir/SHA256SUMS"
    cp "$from_dir/$archive_name" "$archive_file"
    cp "$from_dir/SHA256SUMS" "$sums_file"
  else
    release_url="${base_url}/v${version}"
    say "downloading ${release_url}/${archive_name}"
    download_file "${release_url}/${archive_name}" "$archive_file"
    download_file "${release_url}/SHA256SUMS" "$sums_file"
  fi

  expected_sha=$(lookup_expected_sha256 "$sums_file" "$archive_name")
  [ -n "$expected_sha" ] || die "SHA256SUMS does not contain an entry for ${archive_name}"
  actual_sha=$(sha256_file "$archive_file")
  if [ "$actual_sha" != "$expected_sha" ]; then
    die "SHA-256 checksum mismatch for ${archive_name} (expected ${expected_sha}, got ${actual_sha})"
  fi
  say "verified SHA-256 (${actual_sha})"

  toolchains_dir="$prefix/toolchains"
  mkdir -p "$toolchains_dir" "$prefix/bin"
  stage_dir="$toolchains_dir/.stage.$$"
  rm -rf "$stage_dir"
  mkdir -p "$stage_dir"

  tar -xzf "$archive_file" -C "$stage_dir"

  extracted_root=""
  for cand_root in \
    "$stage_dir/heyon-${version}-${target}" \
    "$stage_dir/heyon-${version}-${target}-slim" \
    "$stage_dir/hey-${version}-${target}" \
    "$stage_dir"
  do
    if [ -x "$cand_root/bin/heyon" ]; then
      extracted_root="$cand_root"
      break
    fi
  done
  [ -n "$extracted_root" ] || die "unexpected archive layout: missing bin/heyon"

  install_dir="$toolchains_dir/$version"
  rm -rf "$install_dir"
  mv "$extracted_root" "$install_dir"
  rm -rf "$stage_dir"

  if [ "$runtime_only" -eq 1 ]; then
    say "pruning dev/IDE/cross-compile tools (--runtime-only mode)"
    rm -f \
      "$install_dir/bin/heyon-package" \
      "$install_dir/bin/heyon-packager" \
      "$install_dir/bin/heyon-install" \
      "$install_dir/bin/heyon-lsp" \
      "$install_dir/bin/heyon-fix" \
      "$install_dir/bin/heyon-explain" \
      "$install_dir/bin/heyon-audit" \
      "$install_dir/bin/heyon-native" \
      "$install_dir/libexec/hey/hey-lsp" \
      "$install_dir/libexec/hey/hey-repl" \
      "$install_dir/libexec/hey/hey-fix" \
      "$install_dir/libexec/hey/hey-explain" \
      "$install_dir/libexec/hey/hey-audit" \
      "$install_dir/libexec/hey/hey-native-gen" \
      "$install_dir/libexec/hey/hey-package" \
      "$install_dir/libexec/hey/hey-packager" \
      "$install_dir/libexec/hey/hey-install"
    if [ -d "$install_dir/lib/hey/targets" ]; then
      for tdir in "$install_dir/lib/hey/targets"/*; do
        [ -e "$tdir" ] || continue
        if [ "$(basename "$tdir")" != "$target" ]; then
          rm -rf "$tdir"
        fi
      done
    fi
    if [ -d "$install_dir/libexec/hey/codegen/stubs" ]; then
      for sdir in "$install_dir/libexec/hey/codegen/stubs"/*; do
        [ -e "$sdir" ] || continue
        if [ "$(basename "$sdir")" != "$target" ]; then
          rm -rf "$sdir"
        fi
      done
    fi
    printf 'runtime-only\n' > "$install_dir/INSTALL_MODE.txt"
  else
    printf 'full-sdk\n' > "$install_dir/INSTALL_MODE.txt"
  fi

  atomic_symlink "toolchains/$version" "$prefix/current"
  if [ "$runtime_only" -eq 1 ]; then
    rm -f \
      "$prefix/bin/heyon-compile" "$prefix/bin/heyon-package" "$prefix/bin/heyon-packager" "$prefix/bin/heyon-install" \
      "$prefix/bin/heyon-lsp" "$prefix/bin/heyon-fix" "$prefix/bin/heyon-audit" "$prefix/bin/heyon-explain" "$prefix/bin/heyon-native"
    atomic_symlink "../current/bin/heyon" "$prefix/bin/heyon"
  else
    atomic_symlink "../current/bin/heyon" "$prefix/bin/heyon"
    for tool in heyon-compile heyon-package heyon-packager heyon-install heyon-lsp heyon-fix heyon-rebrand heyon-audit heyon-explain heyon-native hey-compile hey-package hey-packager hey-install; do
      if [ -x "$install_dir/bin/$tool" ] || [ -L "$install_dir/bin/$tool" ]; then
        atomic_symlink "../current/bin/$tool" "$prefix/bin/$tool"
      fi
    done
  fi

  if [ "$install_alias" -eq 1 ]; then
    if other_hey=$(existing_non_heyon_hey "$prefix/bin"); then
      say "skipping native 'hey' symlink because another 'hey' exists on PATH: $other_hey"
      rm -f "$prefix/bin/hey"
    else
      atomic_symlink "heyon" "$prefix/bin/hey"
    fi
  else
    rm -f "$prefix/bin/hey"
  fi

  if [ -n "$targets_csv" ]; then
    old_ifs=$IFS
    IFS=,
    for extra_t in $targets_csv; do
      IFS=$old_ifs
      if [ -n "$extra_t" ]; then
        if [ -n "$from_dir" ] && [ -f "$from_dir/heyon-target-${version}-${extra_t}.tar.gz" ]; then
          "$prefix/bin/heyon" target add "$extra_t" --from-archive "$from_dir/heyon-target-${version}-${extra_t}.tar.gz"
        elif [ -n "$from_dir" ] && [ -f "$from_dir/hey-target-${version}-${extra_t}.tar.gz" ]; then
          "$prefix/bin/heyon" target add "$extra_t" --from-archive "$from_dir/hey-target-${version}-${extra_t}.tar.gz"
        else
          "$prefix/bin/heyon" target add "$extra_t"
        fi
      fi
      IFS=,
    done
    IFS=$old_ifs
  fi

  if [ "$modify_path" -eq 1 ]; then
    update_shell_path "$prefix/bin"
  fi

  say "running heyon doctor"
  "$prefix/bin/heyon" doctor

  say "installation complete: $prefix/bin/heyon"
}

main "$@"
