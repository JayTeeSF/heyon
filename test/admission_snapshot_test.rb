#!/usr/bin/env ruby
# frozen_string_literal: true

# One admitted dependency graph and real artifact inputs (0.99.613a roadmap step 7; audit findings 18, 23-26).
#
# Every source unit of a program is read once and parsed once per compilation, whichever workflow asks for it:
# Ehy template discovery rounds, REPL session settling, the `hey FILE` and `hey -e` launcher and its
# test expectations, and the public `hey phase` interface. Reads and parses are counted from the native phase
# profile (JYT_PHASE_PROFILE) of the native products, never inferred from source text.
#
# The public phase interface consumes the previous phase's versioned artifact: `hey phase hir` an admitted
# program, `hey phase mir` a HIR artifact. An artifact whose format, version, producer or source identity does
# not hold is refused before any phase runs, and the file name plays no part in the decision.
#
# Usage: ruby test/admission_snapshot_test.rb   (needs `make all`; uses bin/jayotee and build/ native products)

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
HEY = File.join(ROOT, 'bin/jayotee')
PIPELINE = File.join(ROOT, 'build/jyt-selfc-pipeline')
RESOLVER = File.join(ROOT, 'build/jyt-resolve')

$checks = 0
$failures = []

def check(label, cond, detail = '')
  $checks += 1
  if cond
    puts "  PASS: #{label}"
  else
    msg = detail.to_s.empty? ? label : "#{label} (#{detail})"
    warn "  FAIL: #{msg}"
    $failures << msg
  end
end

[HEY, PIPELINE, RESOLVER].each do |product|
  abort "admission snapshot test: native product missing: #{product}; run make all" unless File.executable?(product)
end

WORK = Dir.mktmpdir('admission-snapshot-')
at_exit { FileUtils.rm_rf(WORK) if $failures.empty? }

def base_env(extra = {})
  env = ENV.to_h.select { |key, _| key.start_with?('HEY_') }.transform_values { nil }
  env.merge('JYT_ROOT' => ROOT, 'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
            'JYT_CACHE_HOME' => File.join(WORK, 'cache'), 'TMPDIR' => File.join(WORK, 'tmp')).merge(extra)
end
FileUtils.mkdir_p(File.join(WORK, 'tmp'))

TimedOut = Struct.new(:exitstatus) do
  def success?
    false
  end
end

# Every command is bounded: an artifact mistaken for source text must fail, not spin.
def run(argv, chdir:, profile: nil, env: {}, timeout: 600)
  extra = env.dup
  if profile
    FileUtils.rm_f(profile)
    extra['JYT_PHASE_PROFILE'] = profile
  end
  out_r, out_w = IO.pipe
  err_r, err_w = IO.pipe
  pid = Process.spawn(base_env(extra), *argv, chdir: chdir, out: out_w, err: err_w, pgroup: true)
  out_w.close
  err_w.close
  readers = [Thread.new { out_r.read }, Thread.new { err_r.read }]
  status = nil
  deadline = Time.now + timeout
  while status.nil? && Time.now < deadline
    _pid, status = Process.waitpid2(pid, Process::WNOHANG)
    sleep 0.05 if status.nil?
  end
  if status.nil?
    Process.kill('KILL', -pid) rescue nil
    Process.wait(pid) rescue nil
    return [readers[0].value, readers[1].value + "\n(timed out after #{timeout}s: #{argv.join(' ')})", TimedOut.new(124)]
  end
  [readers[0].value, readers[1].value, status]
end

# {unit => count} of one phase's completed events in a profile.
# A unit spelled relative to the command's directory (a REPL entry's imports) is resolved against `base`.
def counts(profile, phase, base = ROOT)
  out = Hash.new(0)
  return out unless File.exist?(profile)
  File.foreach(profile) do |row|
    next unless row.start_with?("hey_phase=#{phase} ")
    next if row.include?(' event=start ')
    unit = row[/ unit=(.*)$/, 1]
    next unless unit
    path = File.expand_path(unit, base)
    out[File.realpath(path)] += 1 if File.exist?(path)
  end
  out
end

def project(name, files)
  dir = File.join(WORK, name)
  files.each do |rel, text|
    path = File.join(dir, rel)
    FileUtils.mkdir_p(File.dirname(path))
    File.write(path, text)
  end
  File.realpath(dir)
end

def once?(table, path)
  table[File.realpath(path)] == 1
end

# ---- 1. Ehy discovery rounds share one parsed-unit snapshot (finding 18) ----------------------------------------
puts '== Ehy template discovery reads and parses each unit once'
ehy = project('ehy', {
  'main.jyt' => "import 'stdlib:Ehy'\nimport './Helper.jyt'\nprogram\n  print Ehy.render_file_with('views/page.ejyt', {name: Helper.name()})\nend\n",
  'Helper.jyt' => "module Helper\n  fn name()\n    return 'Ada'\n  end\nend\n",
  'views/page.ejyt' => "<p><%= name %></p>\n"
})
profile = File.join(WORK, 'ehy.profile')
_o, e, st = run([PIPELINE, 'resolve-source', File.join(ehy, 'main.jyt'), File.join(WORK, 'ehy.snapshot')], chdir: ehy, profile: profile)
check('Ehy program admits', st.success?, e)
lexed = counts(profile, 'resolver_unit_lex', ehy)
parsed = counts(profile, 'resolver_unit_parse', ehy)
reads = counts(profile, 'resolver_unit_read', ehy)
%w[main.jyt Helper.jyt].each do |rel|
  path = File.join(ehy, rel)
  check("Ehy rounds lex #{rel} once (lexed #{lexed[File.realpath(path)]})", once?(lexed, path))
  check("Ehy rounds parse #{rel} once (parsed #{parsed[File.realpath(path)]})", once?(parsed, path))
  check("Ehy rounds read #{rel} once (read #{reads[File.realpath(path)]})", once?(reads, path))
end
template = File.join(ehy, 'views/page.ejyt')
check("Ehy rounds read the template once (read #{reads[File.realpath(template)]})", once?(reads, template))
check("Ehy rounds parse the template once (parsed #{parsed[File.realpath(template)]})", once?(parsed, template))

# ---- 2. REPL settling shares the graph it settled (finding 18, resolve_admit_session_unit) ----------------------
puts '== REPL session settling reads the entry and its imports once'
repl = project('repl', {
  'entry.jyt' => "import './Lib.jyt'\nsays Lib.twice(x)\n",
  'Lib.jyt' => "module Lib\n  fn twice(v)\n    return v * 2\n  end\nend\n"
})
File.write(File.join(repl, 'session.json'), JSON.generate(
  format: 'jyt-repl-session',
  version: 2,
  session_id: 'snapshot',
  generation: 2,
  bindings: [{ name: 'x' }, { name: 'unused' }],
  committed: [],
  eval: '',
  cwd: repl,
  origins: []
))
profile = File.join(WORK, 'repl.profile')
_o, e, st = run([RESOLVER, '--session', File.join(repl, 'session.json'), File.join(repl, 'entry.jyt'), File.join(WORK, 'repl.snapshot')], chdir: repl, profile: profile)
check('session entry admits', st.success?, e)
reads = counts(profile, 'resolver_unit_read', repl)
lexed = counts(profile, 'resolver_unit_lex', repl)
parsed = counts(profile, 'resolver_unit_parse', repl)
check("settling reads the entry once (read #{reads[File.realpath(File.join(repl, 'entry.jyt'))]})", once?(reads, File.join(repl, 'entry.jyt')))
check("settling lexes the entry once (lexed #{lexed[File.realpath(File.join(repl, 'entry.jyt'))]})", once?(lexed, File.join(repl, 'entry.jyt')))
check("settling parses the entry once (parsed #{parsed[File.realpath(File.join(repl, 'entry.jyt'))]})", once?(parsed, File.join(repl, 'entry.jyt')))
check("settling reads the import once (read #{reads[File.realpath(File.join(repl, 'Lib.jyt'))]})", once?(reads, File.join(repl, 'Lib.jyt')))
check("settling lexes the import once (lexed #{lexed[File.realpath(File.join(repl, 'Lib.jyt'))]})", once?(lexed, File.join(repl, 'Lib.jyt')))
check("settling parses the import once (parsed #{parsed[File.realpath(File.join(repl, 'Lib.jyt'))]})", once?(parsed, File.join(repl, 'Lib.jyt')))

# ---- 3. The launcher compiles the graph it keyed, and its expectations (findings 23, 26) ------------------------
puts '== hey FILE compiles the admitted snapshot it keyed the cache with'
launch = project('launch', {
  'main.jyt' => "spec 'first'\n  expect stdout \"first\\n\"\nend\nimport './Lib.jyt'\nprogram\n  says Lib.word()\nend\n",
  'Lib.jyt' => "module Lib\n  fn word()\n    return 'first'\n  end\nend\n"
})
main = File.join(launch, 'main.jyt')
lib = File.join(launch, 'Lib.jyt')
profile = File.join(WORK, 'launch.profile')
out, e, st = run([HEY, main], chdir: launch, profile: profile)
check('cold run prints the program output', st.success? && out == "first\n", "#{out}#{e}")
lexed = counts(profile, 'resolver_unit_lex')
reads = counts(profile, 'resolver_unit_read')
[main, lib].each do |path|
  check("cold run lexes #{File.basename(path)} once across launcher and compiler (lexed #{lexed[File.realpath(path)]})", once?(lexed, path))
  check("cold run reads #{File.basename(path)} once across launcher and compiler (read #{reads[File.realpath(path)]})", once?(reads, path))
end
out, e, st = run([HEY, main], chdir: launch, profile: profile)
check('warm run prints the program output', st.success? && out == "first\n", "#{out}#{e}")
check('warm run admits nothing (index hit)', counts(profile, 'resolver_unit_lex').values.sum.zero? && counts(profile, 'resolver_unit_read').values.sum.zero?, File.exist?(profile) ? File.read(profile) : '')
out, e, st = run([HEY, 'test', main], chdir: launch, profile: profile)
check('hey --test passes from the cached admission', st.success? && out.include?('PASS: first'), "#{out}#{e}")
check('hey --test reads no source for its expectations', counts(profile, 'resolver_unit_read').values.sum.zero? && counts(profile, 'resolver_unit_lex').values.sum.zero?, File.exist?(profile) ? File.read(profile) : '')

# An edit that lands after the launcher admitted the graph (here: while the compiler starts) must not leak into the
# executable published under the earlier key. The pipeline wrapper edits both files, then runs the real pipeline.
edited_main = "spec 'second'\n  expect stdout \"second\\n\"\nend\nimport './Lib.jyt'\nprogram\n  says Lib.word()\nend\n"
edited_lib = "module Lib\n  fn word()\n    return 'second'\n  end\nend\n"
File.write(main, File.read(main).sub("'first'", "'first-b'"))
wrapper = File.join(WORK, 'editing-pipeline')
File.write(File.join(WORK, 'edited_main.jyt'), edited_main)
File.write(File.join(WORK, 'edited_lib.jyt'), edited_lib)
File.write(wrapper, <<~SH)
  #!/bin/sh
  if [ ! -f "#{WORK}/edited.done" ]; then
    : > "#{WORK}/edited.done"
    cp "#{WORK}/edited_main.jyt" "#{main}"
    cp "#{WORK}/edited_lib.jyt" "#{lib}"
  fi
  exec "#{PIPELINE}" "$@"
SH
FileUtils.chmod(0o755, wrapper)
out, e, st = run([HEY, 'test', main], chdir: launch, env: { 'JYT_PIPELINE_BIN' => wrapper })
check('an edit after admission does not reach the executable or its expectations', st.success? && out.include?('PASS: first-b') && !out.include?('second'), "#{out}#{e}")
out, e, st = run([HEY, main], chdir: launch, profile: profile)
check('the next run sees the edit (cache invalidated by the snapshot digests)', st.success? && out == "second\n", "#{out}#{e}")
check("the invalidated run lexes the edited unit once (lexed #{counts(profile, 'resolver_unit_lex')[File.realpath(lib)]})", once?(counts(profile, 'resolver_unit_lex'), lib))

# ---- 5. The public phase interface consumes artifacts (finding 25; pipeline phase inputs) -----------------------
puts '== hey phase consumes the previous phase artifact and validates it'
phase = project('phase', {
  'main.jyt' => "import './Lib.jyt'\nprogram\n  says Lib.word()\nend\n",
  'Lib.jyt' => "module Lib\n  fn word()\n    return 'phase'\n  end\nend\n"
})
pmain = File.join(phase, 'main.jyt')
original_digest = Digest::SHA256.hexdigest(File.read(pmain))
admitted = File.join(WORK, 'program.snapshot')
_o, e, st = run([HEY, 'phase', 'admit', pmain, '-o', admitted], chdir: phase)
check('hey phase admit writes the admitted program', st.success? && File.file?(admitted), e)
File.write(pmain, File.read(pmain).sub('says', "says 'edited'\n  says"))
hir = File.join(WORK, 'program.hirdata')
profile = File.join(WORK, 'phase.profile')
_o, e, st = run([HEY, 'phase', 'hir', admitted, '-o', hir], chdir: phase, profile: profile, timeout: 120)
check('hey phase hir consumes the admitted program (no file-name rule)', st.success? && File.file?(hir), e)
check('hey phase hir reads no source', counts(profile, 'resolver_unit_read').values.sum.zero? && counts(profile, 'resolver_unit_lex').values.sum.zero?, File.exist?(profile) ? File.read(profile) : '')
hir_record = File.file?(hir) ? (JSON.parse(File.read(hir)) rescue nil) : nil
held = hir_record.is_a?(Hash) ? (hir_record.dig('hir', 'source_identity', 'source_sha256') || hir_record.dig('source_identity', 'source_sha256')) : nil
check('the HIR is the snapshot, not the edited file', held == original_digest, held.inspect)
mir = File.join(WORK, 'program.mirdata')
_o, e, st = run([HEY, 'phase', 'mir', hir, '-o', mir], chdir: phase, profile: profile)
check('hey phase mir consumes the HIR artifact', st.success? && File.file?(mir), e)
check('hey phase mir reads no source', counts(profile, 'resolver_unit_read').values.sum.zero?, File.exist?(profile) ? File.read(profile) : '')
ll = File.join(WORK, 'program.ll')
_o, e, st = run([HEY, 'phase', 'llvm', mir, '-o', ll], chdir: phase)
check('hey phase llvm consumes the MIR artifact', st.success? && File.file?(ll), e)

refuse = lambda do |label, phase_name, input, pattern|
  out_path = File.join(WORK, 'refused.out')
  FileUtils.rm_f(out_path)
  _o, err, status = run([HEY, "phase", phase_name, input, "-o", out_path], chdir: phase, timeout: 120)
  check("refuses #{label}", status.exitstatus == 2 && !File.exist?(out_path) && err.match?(pattern), "exit=#{status.exitstatus} #{err}")
end
record = File.file?(admitted) ? JSON.parse(File.read(admitted)) : {}
write_variant = lambda do |name, value|
  path = File.join(WORK, name)
  File.write(path, value.is_a?(String) ? value : JSON.generate(value))
  path
end
refuse.call('source text given to hey phase hir', 'hir', pmain, /admitted program/)
refuse.call('a truncated artifact', 'hir', write_variant.call('truncated.snapshot', File.read(admitted)[0, 200]), /JSON/)
refuse.call('an unknown admitted version', 'hir', write_variant.call('version.snapshot', record.merge('version' => 99)), /version/)
refuse.call('a missing producer', 'hir', write_variant.call('noproducer.snapshot', record.reject { |k, _| k == 'producer' }), /producer/)
refuse.call('another producer', 'hir', write_variant.call('producer.snapshot', record.merge('producer' => (record['producer'] || {}).merge('version' => '0.0.0'))), /producer/)
tampered = JSON.parse(JSON.generate(record))
units = tampered.dig('snapshot', 'parse_artifact', 'units') || []
units[0]['source']['text'] += "\n# tampered\n" if units[0]
refuse.call('a unit whose held bytes contradict its digest', 'hir', write_variant.call('tampered.snapshot', tampered), /digest|identity/)
refuse.call('a HIR artifact given to hey phase hir', 'hir', hir, /admitted program/)
refuse.call('an admitted program given to hey phase mir', 'mir', admitted, /HIR artifact/)
hir_variant = File.file?(hir) ? JSON.parse(File.read(hir)) : {}
refuse.call('a HIR artifact with an unknown version', 'mir', write_variant.call('version.hirdata', hir_variant.merge('version' => 99)), /version/)
refuse.call('a HIR artifact from another producer', 'mir', write_variant.call('producer.hirdata', hir_variant.merge('producer' => (hir_variant['producer'] || {}).merge('version' => '0.0.0'))), /producer/)
refuse.call('a HIR artifact with an invalid source digest', 'mir', write_variant.call('digest.hirdata', hir_variant.merge('source_identity' => (hir_variant['source_identity'] || {}).merge('source_sha256' => 'bad'))), /digest|identity/)
mir_variant = File.file?(mir) ? JSON.parse(File.read(mir), max_nesting: false) : {}
refuse.call('source text given to hey phase llvm', 'llvm', pmain, /MIR artifact/)
refuse.call('a HIR artifact given to hey phase llvm', 'llvm', hir, /MIR artifact/)
refuse.call('a MIR artifact with an unknown version', 'llvm', write_variant.call('version.mirdata', mir_variant.merge('version' => 99)), /version/)
refuse.call('a MIR artifact from another producer', 'llvm', write_variant.call('producer.mirdata', mir_variant.merge('producer' => (mir_variant['producer'] || {}).merge('version' => '0.0.0'))), /producer/)
refuse.call('a MIR artifact with an invalid source digest', 'llvm', write_variant.call('digest.mirdata', mir_variant.merge('source_identity' => (mir_variant['source_identity'] || {}).merge('source_sha256' => 'bad'))), /digest|identity/)

puts
if $failures.empty?
  puts "admission snapshot test: #{$checks}/#{$checks} PASS"
else
  warn "admission snapshot test: #{$failures.length} of #{$checks} FAILED (evidence #{WORK})"
  exit 1
end
