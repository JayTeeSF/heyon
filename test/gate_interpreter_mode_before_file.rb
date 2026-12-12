#!/usr/bin/env ruby
# A hey mode goes BEFORE FILE (L-CLI-21: every argument after FILE belongs to the program). A caller that spells
# `<runner> FILE.jyt --test` hands the flag to the program: the spec block never runs, and the call still exits 0.
# This census refuses that spelling in every script, gate, tool and spec.
#   ruby test/gate_interpreter_mode_before_file.rb [ROOT]
# RED control: a scratch file with the old spelling is refused.
require 'tmpdir'
root = File.expand_path(ARGV[0] || File.join(__dir__, '..'))
# A .jyt path (or a variable naming one) followed by --test as the next argument.
PATTERN = Regexp.union(
  /\.hey["')]*\s*,?\s*["']?--test\b/,                                       # FILE.jyt --test
  /(?<![\w.'"])(?:fixture|source|spec|path|probe|src|tool|program|unknown)\s*,\s*["']--test["']/, # Ruby [.., source, '--test']
  /"?\$\{?(?:fixture|source|spec|src|SRC|path|probe|program|tool)\}?"?\s+--test\b/,  # shell "$src" --test
  /--test["']?\s*,?\s*["']?--["']?(\s|,|$)/,                                     # FILE --test -- ARGS
  /\$\((?:fixture|source)\s+--test\b/                                            # "$(fixture --test NAME)"
)
ALLOWED = [
  'test/gate_user_cli_contract.sh',           # proves `hey FILE --test` hands --test to the program
  'test/cli_eval_and_flags_test.rb',          # tests `hey -- -dash.jyt` (-- before dash-prefixed FILE)
  'test/gate_interpreter_mode_before_file.rb' # this census
].freeze
def offenders(root, files)
  files.flat_map do |rel|
    text = File.read(File.join(root, rel), mode: 'rb').force_encoding('UTF-8')
    next [] unless text.valid_encoding?
    # A backslash-continued shell command is one line: `heyc FILE \\\n  --test -- ARGS` is the same call.
    joined = text.gsub(/\\\n\s*/) { ' ' * 0 + ' ' }
    joined.each_line.with_index(1).filter_map do |line, number|
      next if line.lstrip.start_with?('#') || line.include?('Text.contains?')
      "#{rel}:#{number}: #{line.strip[0, 160]}" if line =~ PATTERN
    end
  end
end
listed = Dir.chdir(root) do
  `git ls-files -- test tools bin libexec specs examples Makefile`.split("\n")
    .select { |f| File.file?(f) && f !~ /\.(md|tsv|txt|json|mir|ll|c|h|inc)\z/ && f !~ %r{\Atest/fixtures/} }
end
Dir.mktmpdir do |dir|
  File.write(File.join(dir, 'red.sh'), %(#!/bin/sh\nbin/hey test/minispec/x_spec.jyt --test -- a b\n))
  abort 'mode before FILE: FAIL: RED control `hey FILE.jyt --test` was not refused' if offenders(dir, ['red.sh']).empty?
end
bad = offenders(root, listed - ALLOWED)
unless bad.empty?
  warn "mode before FILE: FAIL: #{bad.size} call(s) hand a hey mode to the program:"
  bad.each { |row| warn "  #{row}" }
  exit 1
end
puts "mode before FILE: PASS: #{listed.size - ALLOWED.size} files; no `FILE --test` spelling (RED control refused)"
