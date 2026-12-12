#!/usr/bin/env ruby
# frozen_string_literal: true
# tools/check_citations.jyt --relocate, proven on fixtures the tree cannot change (test/fixtures/citations/relocate/).
# A scratch Git root holds a cited file committed in its old form and then replaced by its moved form; the docs
# cite the old line numbers and quote the line. Required:
#   moved_unique  every quote occurs exactly once in the moved file: the numbers are rewritten in place;
#   ambiguous     the quote occurs twice: the file is byte-identical afterwards and the citation is reported refused;
#   gone          the quote is nowhere: byte-identical, reported refused;
#   unchanged     a matching quote, a bare citation, a withdrawn one and a NOT-A-CITATION line: byte-identical, unreported;
#   range         a `lo-hi` citation: refused without --base; with --base HEAD (where the quote was inside the range)
#                 both ends move by the distance the quote moved.
# A second run over the result relocates nothing more. Run by test/gate_citation_ratchet.sh's instrument self-test.
require 'fileutils'
require 'open3'
require 'tmpdir'

root = File.expand_path('..', __dir__)
hey_bin = File.executable?(File.join(root, 'build/jayotee')) ? File.join(root, 'build/jayotee') : File.join(root, 'bin/jayotee')
tool = File.join(root, 'tools/check_citations.jyt')
fixtures = File.join(root, 'test/fixtures/citations/relocate')
docs = %w[moved_unique ambiguous gone unchanged range]
fail_check = ->(message) { abort "citation_relocate=FAIL #{message}" }

Dir.mktmpdir('hey-cite-relocate-') do |scratch|
  work = File.realpath(scratch)
  git = ->(*args) do
    out, status = Open3.capture2e('git', '-C', work, '-c', 'user.name=gate', '-c', 'user.email=gate@example.invalid', *args)
    fail_check.call("git #{args.join(' ')}: #{out}") unless status.success?
  end
  FileUtils.mkdir_p([File.join(work, 'data'), File.join(work, 'docs')])
  FileUtils.cp(File.join(fixtures, 'cited.base.txt'), File.join(work, 'data/cited.txt'))
  docs.each { |name| FileUtils.cp(File.join(fixtures, "#{name}.md"), File.join(work, "docs/#{name}.md")) }
  git.call('init', '-q')
  git.call('add', '-A')
  git.call('commit', '-q', '-m', 'base')
  FileUtils.cp(File.join(fixtures, 'cited.moved.txt'), File.join(work, 'data/cited.txt'))

  relocate = ->(*extra) do
    out, err, status = Open3.capture3(hey_bin, tool, '--root', work, '--relocate', *extra, File.join(work, 'docs'))
    fail_check.call("--relocate #{extra.join(' ')} exited #{status.exitstatus}: #{err}") unless status.success?
    out
  end
  same = ->(name, expected) do
    got = File.read(File.join(work, "docs/#{name}.md"))
    want = File.read(File.join(fixtures, expected))
    fail_check.call("#{name}.md is not #{expected}:\n#{got}") unless got == want
  end

  report = relocate.call
  fail_check.call("report without --base:\n#{report}") unless report == File.read(File.join(fixtures, 'report.expected.tsv'))
  same.call('moved_unique', 'moved_unique.expected.md')
  %w[ambiguous gone unchanged range].each { |name| same.call(name, "#{name}.md") }

  report = relocate.call('--base', 'HEAD')
  fail_check.call("report with --base HEAD:\n#{report}") unless report == File.read(File.join(fixtures, 'report_base.expected.tsv'))
  same.call('range', 'range.expected.md')
  same.call('moved_unique', 'moved_unique.expected.md')
  %w[ambiguous gone unchanged].each { |name| same.call(name, "#{name}.md") }

  again = relocate.call('--base', 'HEAD')
  fail_check.call("a second run relocated again:\n#{again}") unless again.lines.last == "relocate relocated=0 refused=2\n"
end
puts 'citation_relocate=PASS moved-unique rewritten; ambiguous, gone refused; unchanged untouched; range by --base only'
