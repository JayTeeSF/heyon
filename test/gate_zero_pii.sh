#!/usr/bin/env sh
# Permanent zero-PII & personal-reference repository hygiene gate.
# Fails closed if any personal username, private app name, personal domain,
# local build volume path, hardcoded /Users/ home path, private LAN IP, or
# personal email appears anywhere in repository file paths or text contents.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

exec ruby - "$ROOT" <<'RUBY'
# frozen_string_literal: true

root = ARGV[0]

BANNED_CI = /jthomas|elders_prayer|elders-prayer|recall_coach|recall-coach|my_queue|my-queue|jayteesf\.com|jayteesf\.github\.io|\/Volumes\/HeyBuilds|gippipity|mmeow|vss_sync|vss-sync|hey-lang-bootstrap-plan|cagents/i
BANNED_JAYTEESF = /jayteesf/i
ALLOWED_JAYTEESF_URL = %r{https://github\.com/JayTeeSF/(?:heyon|hey-lang)(?:/releases/download)?|\bJayTeeSF/heyon(?:-ops|-coach|-toolchain)?\b}
ALLOWED_BRAND_ORG_LINES = %r{"lang_org":\s*"JayTeeSF"|`JayTeeSF`}
ALLOWED_INSTALLER_GATE_LINE = "'JayTeeSF/hey-lang'"
BANNED_HOME = %r{/Users/}
BANNED_LAN_IP = /\b192\.168\.\d{1,3}\.\d{1,3}\b/
PERSONAL_EMAIL = /(?<![A-Za-z0-9_.+*\/-])([A-Za-z0-9][A-Za-z0-9._%+-]*@(?!example\.(?:com|org|net|test|invalid|md)\b|heyon\.dev\b|heyon\.org\b|hey-lang\.org\b|test\.(?:com|local)\b|localhost\b|mailinator\.com\b|x\.org\b|users\.noreply\.github\.com\b|foo\.com\b|bar\.com\b|acme\.com\b|domain\.com\b|company\.com\b|mail\.com\b|hey\.local\b|my\.app\b)[A-Za-z0-9.-]+\.[A-Za-z]{2,})\b/

violations = []
scanned = 0

Dir.glob(File.join(root, '**', '*'), File::FNM_DOTMATCH).sort.each do |path|
  rel = path.delete_prefix("#{root}/")
  next if rel == '.' || rel == '..'
  next if rel == '.git' || rel.start_with?('.git/')
  next if rel == 'build' || rel.start_with?('build/')
  next if rel == 'test/gate_zero_pii.sh'

  if rel.match?(BANNED_CI) || rel.match?(BANNED_JAYTEESF)
    violations << "PATH #{rel}"
  end

  next if File.directory?(path) || File.symlink?(path)

  raw = File.binread(path)
  next if raw.include?("\x00")

  scanned += 1
  text = raw.force_encoding('UTF-8').scrub('')
  text.each_line.with_index(1) do |line, lineno|
    hit = nil
    if line.match?(BANNED_CI)
      hit = 'banned-identifier'
    elsif line.match?(BANNED_JAYTEESF)
      cleaned = line.gsub(ALLOWED_JAYTEESF_URL, '')
      cleaned = cleaned.gsub(ALLOWED_BRAND_ORG_LINES, '') if rel == 'brand.json' || rel == 'TRADEMARKS.md'
      cleaned = cleaned.gsub(ALLOWED_INSTALLER_GATE_LINE, '') if rel == 'test/gate_v619a_zero_dep_cross_sdk.sh'
      hit = 'banned-jayteesf' if cleaned.match?(BANNED_JAYTEESF)
    elsif line.match?(BANNED_HOME)
      hit = 'hardcoded-users-path'
    elsif line.match?(BANNED_LAN_IP)
      hit = 'private-lan-ip'
    elsif (m = line.match(PERSONAL_EMAIL))
      hit = "personal-email(#{m[1]})"
    end

    if hit
      violations << "#{rel}:#{lineno} [#{hit}]: #{line.strip[0, 140]}"
    end
  end
end

if violations.empty?
  puts "gate_zero_pii: PASS (0 hits across #{scanned} text files)"
  exit 0
end

warn "gate_zero_pii: RED (#{violations.size} violation(s) across #{scanned} text files)"
violations.first(50).each { |v| warn "  - #{v}" }
warn "  ... (#{violations.size - 50} more)" if violations.size > 50
exit 1
RUBY
