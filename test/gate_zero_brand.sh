#!/usr/bin/env sh
# SPDX-License-Identifier: MPL-2.0
# Parameterized zero-old-brand repository ratchet gate.
# Enforces 4 zero-tolerance invariants derived strictly from --forbid <old-brand.json>:
#   1. Zero files with forbidden extensions (lang_ext, lang_tmpl_ext, lang_ui_ext, lang_mod_ext).
#   2. Zero filenames matching forbidden brand tokens (*<slug>*, <pkg_prefix>*, <cli>*, <ShortPascal>*).
#   3. Zero `module <ShortPascal>*` declarations across source trees.
#   4. Zero forbidden manifest filenames (lang_manifest, lang_lockfile, lang_native_manifest, lang_install_receipt).
#
# Usage:
#   sh test/gate_zero_brand.sh --forbid <old-brand.json> [--target <dir>]
set -eu

FORBID=""
TARGET="."

while [ $# -gt 0 ]; do
  case "$1" in
    --forbid)
      FORBID="${2:-}"
      shift 2
      ;;
    --target)
      TARGET="${2:-}"
      shift 2
      ;;
    -h|--help)
      printf 'Usage: %s --forbid <old-brand.json> [--target <dir>]\n' "$0"
      exit 0
      ;;
    *)
      printf 'gate_zero_brand: unknown option: %s\n' "$1" >&2
      exit 64
      ;;
  esac
done

if [ -z "$FORBID" ]; then
  printf 'gate_zero_brand: --forbid <old-brand.json> is required\n' >&2
  exit 64
fi
if [ ! -f "$FORBID" ]; then
  printf 'gate_zero_brand: brand file not found: %s\n' "$FORBID" >&2
  exit 66
fi
if [ ! -d "$TARGET" ]; then
  printf 'gate_zero_brand: target directory not found: %s\n' "$TARGET" >&2
  exit 66
fi

exec ruby - "$FORBID" "$TARGET" <<'RUBY'
# frozen_string_literal: true

require 'json'
require 'open3'

forbid_path = File.expand_path(ARGV[0])
target_root = File.expand_path(ARGV[1])

brand = JSON.parse(File.read(forbid_path))
lang_slug = brand.fetch('lang_slug').to_s
lang_cli = brand.fetch('lang_cli').to_s
lang_ext = brand.fetch('lang_ext').to_s
lang_tmpl_ext = brand.fetch('lang_tmpl_ext').to_s
lang_ui_ext = brand.fetch('lang_ui_ext').to_s
lang_mod_ext = brand.fetch('lang_mod_ext').to_s
lang_pkg_prefix = brand.fetch('lang_pkg_prefix').to_s
lang_manifest = brand.fetch('lang_manifest').to_s
lang_lockfile = brand.fetch('lang_lockfile').to_s
short_lower = (brand['lang_short_lower'] || lang_ext.delete_prefix('.')).to_s
short_pascal = (brand['lang_short_pascal'] || (short_lower[0].upcase + short_lower[1..])).to_s
native_manifest = (brand['lang_native_manifest'] || "#{short_lower}.native.json").to_s
install_receipt = (brand['lang_install_receipt'] || ".#{short_lower}-package-install.json").to_s

SKIP_DIRS = %w[.git build .build-cache node_modules].freeze

def collect_paths(root)
  if File.exist?(File.join(root, '.git'))
    stdout, _stderr, status = Open3.capture3('git', '-C', root, 'ls-files', '-z', '--cached', '--others', '--exclude-standard')
    if status.success?
      listed = stdout.split("\x00").reject(&:empty?).uniq
      existing = listed.select do |rel|
        top = rel.split('/', 2).first
        next false if SKIP_DIRS.include?(top)

        full = File.join(root, rel)
        File.exist?(full) || File.symlink?(full)
      end
      return existing.sort unless existing.empty?
    end
  end
  out = []
  stack = [root]
  until stack.empty?
    dir = stack.pop
    Dir.children(dir).sort.each do |name|
      next if SKIP_DIRS.include?(name)

      full = File.join(dir, name)
      rel = full.delete_prefix("#{root}/")
      if File.directory?(full) && !File.symlink?(full)
        stack << full
      else
        out << rel
      end
    end
  end
  out.sort
end

files = collect_paths(target_root)

# 1. Forbidden extensions
forbidden_exts = [lang_ext, lang_tmpl_ext, lang_ui_ext, lang_mod_ext].reject(&:empty?).uniq
c1 = files.select { |rel| forbidden_exts.any? { |ext| rel.end_with?(ext) } }

# 2. Forbidden brand filenames
slug_rx = Regexp.new(Regexp.escape(lang_slug), Regexp::IGNORECASE)
cli_rx = Regexp.new("\\A#{Regexp.escape(lang_cli)}(?:\\z|[-_.])", Regexp::IGNORECASE)
pkg_rx = Regexp.new("\\A#{Regexp.escape(lang_pkg_prefix)}")
short_dash_rx = Regexp.new("\\A#{Regexp.escape(short_lower)}-")
pascal_rx = Regexp.new("\\A#{Regexp.escape(short_pascal)}[A-Z]")

c2 = files.select do |rel|
  base = File.basename(rel)
  rel.match?(slug_rx) || base.match?(cli_rx) || base.match?(pkg_rx) || base.match?(short_dash_rx) || base.match?(pascal_rx)
end

# 3. Forbidden `module <ShortPascal>*` declarations across source trees
module_rx = Regexp.new("^\\s*module\\s+#{Regexp.escape(short_pascal)}[A-Z]")
source_roots = %w[compiler stdlib tools specs examples test challenges ecosystem src lib]
c3 = []
files.each do |rel|
  top = rel.split('/', 2).first
  next unless source_roots.include?(top) || files.size <= 200

  full = File.join(target_root, rel)
  next unless File.file?(full) && !File.symlink?(full)

  raw = File.binread(full)
  next if raw.include?("\x00")

  raw.force_encoding('UTF-8').scrub('').each_line.with_index(1) do |line, lineno|
    c3 << "#{rel}:#{lineno}: #{line.strip}" if line.match?(module_rx)
  end
end

# 4. Forbidden manifests
forbidden_manifests = [lang_manifest, lang_lockfile, native_manifest, install_receipt].reject(&:empty?).uniq
c4 = files.select { |rel| forbidden_manifests.include?(File.basename(rel)) }

if c1.empty? && c2.empty? && c3.empty? && c4.empty?
  puts "gate_zero_brand: PASS (forbid=#{lang_slug}/#{short_lower}, 0/0/0/0 across #{files.size} files)"
  exit 0
end

warn "gate_zero_brand: RED (forbid=#{lang_slug}/#{short_lower}, #{c1.size}/#{c2.size}/#{c3.size}/#{c4.size})"
unless c1.empty?
  warn "  [1/4] forbidden extensions (#{c1.size}):"
  c1.first(15).each { |x| warn "    - #{x}" }
end
unless c2.empty?
  warn "  [2/4] forbidden brand filenames (#{c2.size}):"
  c2.first(15).each { |x| warn "    - #{x}" }
end
unless c3.empty?
  warn "  [3/4] forbidden module declarations (#{c3.size}):"
  c3.first(15).each { |x| warn "    - #{x}" }
end
unless c4.empty?
  warn "  [4/4] forbidden manifests (#{c4.size}):"
  c4.first(15).each { |x| warn "    - #{x}" }
end
exit 1
RUBY
