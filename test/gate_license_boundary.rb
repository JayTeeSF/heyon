#!/usr/bin/env ruby
# SPDX-License-Identifier: MPL-2.0
# frozen_string_literal: true

# Permanent multi-license boundary & 100% REUSE 3.2 coverage gate.
# Enforces:
# 1. All required legal/policy files exist and verbatim SPDX license texts are present.
# 2. Every tracked file (`git ls-files`) resolves to exactly one approved SPDX license
#    (`MPL-2.0`, `Apache-2.0`, or `CC-BY-4.0`) via REUSE.toml and/or in-file SPDX header,
#    with 0 unclear files and 0 conflicts between headers and REUSE.toml.
# 3. Zero boundary leaks:
#    - No `Apache-2.0` `.hey` file directly or transitively imports any `MPL-2.0` `.hey` file.
#    - No `Apache-2.0` `runtime/` C/H/inc file `#include`s any `MPL-2.0` file.

require 'open3'

ROOT = File.expand_path('..', __dir__)

REQUIRED_FILES = %w[
  LICENSE
  NOTICE
  REUSE.toml
  TRADEMARKS.md
  TRADEMARKS.md.ehey
  LICENSES/MPL-2.0.txt
  LICENSES/Apache-2.0.txt
  LICENSES/CC-BY-4.0.txt
].freeze

LICENSE_SIGNATURES = {
  'LICENSES/MPL-2.0.txt' => 'Mozilla Public License Version 2.0',
  'LICENSES/Apache-2.0.txt' => 'Apache License',
  'LICENSES/CC-BY-4.0.txt' => 'Attribution 4.0 International'
}.freeze

APPROVED_LICENSES = %w[MPL-2.0 Apache-2.0 CC-BY-4.0].freeze

failures = []

REQUIRED_FILES.each do |rel|
  full = File.join(ROOT, rel)
  if !File.file?(full) || File.size(full) == 0
    failures << "missing or empty required license/policy file: #{rel}"
  end
end

LICENSE_SIGNATURES.each do |rel, needle|
  full = File.join(ROOT, rel)
  next unless File.file?(full)

  body = File.read(full, mode: 'rb').force_encoding('UTF-8').scrub('')
  unless body.include?(needle)
    failures << "license text #{rel} missing expected canonical header #{needle.inspect}"
  end
end

# Minimal, strict FSFE REUSE 3.2 REUSE.toml parser (no external gems required).
def parse_reuse_toml(path)
  annotations = []
  version = nil
  cur = nil
  in_path_array = false

  File.read(path, mode: 'rb').force_encoding('UTF-8').each_line.with_index(1) do |raw, lineno|
    line = raw.sub(/#.*\z/, '').strip
    next if line.empty?

    if in_path_array
      if line == ']'
        in_path_array = false
        next
      end
      line.scan(/"((?:\\.|[^"\\])*)"/) { |m| cur[:paths] << m[0] }
      in_path_array = false if line.end_with?(']')
      next
    end

    if line == '[[annotations]]'
      cur = { paths: [], precedence: 'aggregate', license: nil, copyright: nil, line: lineno }
      annotations << cur
    elsif cur.nil?
      if line =~ /\Aversion\s*=\s*(\d+)\z/
        version = Regexp.last_match(1).to_i
      end
    elsif line =~ /\Apath\s*=\s*\[(.*)\]\z/
      Regexp.last_match(1).scan(/"((?:\\.|[^"\\])*)"/) { |m| cur[:paths] << m[0] }
    elsif line =~ /\Apath\s*=\s*\[(.*)\z/
      Regexp.last_match(1).scan(/"((?:\\.|[^"\\])*)"/) { |m| cur[:paths] << m[0] }
      in_path_array = true
    elsif line =~ /\Apath\s*=\s*"((?:\\.|[^"\\])*)"\z/
      cur[:paths] << Regexp.last_match(1)
    elsif line =~ /\Aprecedence\s*=\s*"([^"]+)"\z/
      cur[:precedence] = Regexp.last_match(1)
    elsif line =~ /\ASPDX-License-Identifier\s*=\s*"([^"]+)"\z/
      cur[:license] = Regexp.last_match(1)
    elsif line =~ /\ASPDX-FileCopyrightText\s*=\s*"([^"]+)"\z/
      cur[:copyright] = Regexp.last_match(1)
    end
  end

  [version, annotations]
end

def glob_to_regex(pattern)
  re = +'\A'
  i = 0
  n = pattern.length
  while i < n
    if pattern[i, 3] == '**/'
      re << '(?:.*/)?'
      i += 3
    elsif pattern[i, 2] == '**'
      re << '.*'
      i += 2
    elsif pattern[i] == '*'
      re << '[^/]*'
      i += 1
    elsif pattern[i] == '?'
      re << '[^/]'
      i += 1
    else
      re << Regexp.escape(pattern[i])
      i += 1
    end
  end
  re << '\z'
  Regexp.new(re)
end

def extract_inline_spdx(full_path)
  return nil unless File.file?(full_path) && !File.symlink?(full_path)

  raw = File.binread(full_path, 4096)
  return nil if raw.nil? || raw.include?("\x00")

  text = raw.force_encoding('UTF-8').scrub('')
  found = []
  text.lines.first(15).each do |line|
    next unless line =~ %r{\A\s*(?:#|//|/\*|\*|<!--)\s*SPDX-License-Identifier:\s*([A-Za-z0-9.+_-]+(?:\s+(?:OR|AND|WITH)\s+[A-Za-z0-9.+_-]+)*)\s*(?:\*/|-->)?\s*\z}
    found << Regexp.last_match(1).strip
  end
  found.uniq
end

reuse_path = File.join(ROOT, 'REUSE.toml')
annotations = []
if File.file?(reuse_path)
  version, annotations = parse_reuse_toml(reuse_path)
  failures << "REUSE.toml must declare version = 1 (got #{version.inspect})" unless version == 1
  failures << 'REUSE.toml contains no [[annotations]] entries' if annotations.empty?
  annotations.each do |ann|
    if ann[:paths].empty?
      failures << "REUSE.toml [[annotations]] at line #{ann[:line]} has empty path list"
    end
    unless APPROVED_LICENSES.include?(ann[:license])
      failures << "REUSE.toml [[annotations]] at line #{ann[:line]} has unapproved license #{ann[:license].inspect}"
    end
    ann[:regexes] = ann[:paths].map { |p| glob_to_regex(p) }
  end
end

stdout, stderr, status = Open3.capture3('git', '-C', ROOT, 'ls-files', '-z')
unless status.success?
  warn "gate_license_boundary: git ls-files failed: #{stderr}"
  exit 2
end
tracked = stdout.split("\x00").reject(&:empty?).sort

file_license = {}
unclear = []
conflicts = []
in_file_header_count = 0

tracked.each do |rel|
  full = File.join(ROOT, rel)
  toml_set = []
  annotations.each do |ann|
    next unless ann[:regexes].any? { |rx| rx.match?(rel) }

    if ann[:precedence] == 'override'
      toml_set = [ann[:license]]
    else
      toml_set << ann[:license] unless toml_set.include?(ann[:license])
    end
  end

  inline_list = extract_inline_spdx(full) || []
  in_file_header_count += 1 unless inline_list.empty?

  if inline_list.size > 1
    conflicts << "#{rel}: multiple conflicting in-file SPDX headers (#{inline_list.join(', ')})"
    next
  end

  if toml_set.size > 1
    conflicts << "#{rel}: conflicting REUSE.toml aggregate rules (#{toml_set.join(', ')})"
    next
  end

  inline_lic = inline_list.first
  toml_lic = toml_set.first

  if inline_lic && toml_lic && inline_lic != toml_lic
    conflicts << "#{rel}: in-file SPDX header (#{inline_lic}) disagrees with REUSE.toml (#{toml_lic})"
    next
  end

  eff = inline_lic || toml_lic
  if eff.nil?
    unclear << rel
  elsif !APPROVED_LICENSES.include?(eff)
    conflicts << "#{rel}: unapproved SPDX identifier #{eff.inspect}"
  else
    file_license[rel] = eff
  end
end

# Boundary check 1: No Apache-2.0 .hey file may directly or transitively import any MPL-2.0 .hey file.
hey_imports = {}
tracked.each do |rel|
  next unless rel.end_with?('.hey', '.hey')

  full = File.join(ROOT, rel)
  next unless File.file?(full)

  body = File.read(full, mode: 'rb').force_encoding('UTF-8').scrub('')
  imps = []
  heredoc = nil
  body.each_line do |line|
    if heredoc
      heredoc = nil if line.strip == heredoc
      next
    end
    stripped = line.lstrip
    next if stripped.start_with?('#')

    if stripped =~ /<<[-~]?['"]?([A-Z_][A-Z0-9_]*)['"]?/
      heredoc = Regexp.last_match(1)
    end
    next unless stripped =~ /\A(?:private\s+)?import\s+['"]([^'"]+)['"]/

    target = Regexp.last_match(1)
    resolved = if target.start_with?('stdlib:')
                 mod = target.delete_prefix('stdlib:')
                 cands = [
                   "stdlib/#{mod}.hey",
                   "stdlib/runtime_bindings/#{mod}.hey",
                   "stdlib/#{mod}.hey",
                   "stdlib/runtime_bindings/#{mod}.hey"
                 ]
                 cands.find { |c| file_license.key?(c) }
               elsif target.end_with?('.hey', '.hey')
                 exp = File.expand_path(target, File.dirname(full))
                 exp.start_with?("#{ROOT}/") ? exp.delete_prefix("#{ROOT}/") : nil
               end
    imps << resolved if resolved && file_license.key?(resolved)
  end
  hey_imports[rel] = imps.uniq
end

boundary_leaks = []

hey_imports.each_key do |src|
  next unless file_license[src] == 'Apache-2.0'

  visited = { src => true }
  queue = [[src, [src]]]
  until queue.empty?
    cur, chain = queue.shift
    (hey_imports[cur] || []).each do |dep|
      if file_license[dep] == 'MPL-2.0'
        boundary_leaks << "HEY IMPORT LEAK: #{(chain + [dep]).join(' -> ')} (#{file_license[src]} -> MPL-2.0)"
        next
      end
      next if visited[dep]

      visited[dep] = true
      queue << [dep, chain + [dep]]
    end
  end
end

# Boundary check 2: No Apache-2.0 runtime/ C/H/inc file may #include any MPL-2.0 file.
tracked.each do |rel|
  next unless rel.start_with?('runtime/')
  next unless rel.end_with?('.c', '.h', '.inc')
  next unless file_license[rel] == 'Apache-2.0'

  full = File.join(ROOT, rel)
  next unless File.file?(full)

  body = File.read(full, mode: 'rb').force_encoding('UTF-8').scrub('')
  body.scan(/^\s*#\s*include\s*"([^"]+)"/) do |m|
    inc = m[0]
    candidates = [
      File.expand_path(inc, File.dirname(full)),
      File.expand_path(inc, File.join(ROOT, 'runtime')),
      File.expand_path(inc, ROOT)
    ]
    resolved = candidates.map { |p| p.start_with?("#{ROOT}/") ? p.delete_prefix("#{ROOT}/") : nil }
                         .find { |r| r && file_license.key?(r) }
    if resolved && file_license[resolved] == 'MPL-2.0'
      boundary_leaks << "C INCLUDE LEAK: #{rel} -> #{resolved} (Apache-2.0 -> MPL-2.0)"
    end
  end
end

counts = Hash.new(0)
file_license.each_value { |lic| counts[lic] += 1 }

if failures.empty? && unclear.empty? && conflicts.empty? && boundary_leaks.empty?
  puts "gate_license_boundary: PASS total_tracked_files=#{tracked.size} mpl2_count=#{counts['MPL-2.0']} apache2_count=#{counts['Apache-2.0']} ccby4_count=#{counts['CC-BY-4.0']} in_file_spdx_headers=#{in_file_header_count} unclear_count=0 conflicts=0 boundary_leaks=0"
  exit 0
end

warn "gate_license_boundary: RED (failures=#{failures.size} unclear=#{unclear.size} conflicts=#{conflicts.size} boundary_leaks=#{boundary_leaks.size})"
failures.first(30).each { |f| warn "  [fail] #{f}" }
unclear.first(30).each { |u| warn "  [unclear] #{u}" }
conflicts.first(30).each { |c| warn "  [conflict] #{c}" }
boundary_leaks.first(30).each { |l| warn "  [leak] #{l}" }
exit 1
