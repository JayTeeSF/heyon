#!/usr/bin/env ruby
# runtime/jyt_abi_id.h is derived from source-owned extern fn declarations in stdlib/runtime_bindings/*.jyt:
# tools/jyt_abi_id.jyt --verify passes on this checkout, and fails when one runtime export is removed or
# re-signed, so a seed or archive compiled against one runtime cannot link against another that changed its
# exports. Interpreter only (hey): no compiler is involved. RED controls: a removed and a re-signed export
# must each make the id stale.
#
#   ruby test/gate_abi_id_covers_exports.rb
require 'open3'
require 'tmpdir'
require 'fileutils'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))

root = File.expand_path('..', __dir__)
clean = ENV.to_h.select { |key, _| key.start_with?('HEY_', 'HTGZ_') }.transform_values { nil }
env = clean.merge('JYT_ROOT' => root, 'JYT_STDLIB_PATH' => root + '/stdlib')
prelude_rel = 'stdlib/runtime_bindings/JytPrelude.jyt'
files_rel = 'stdlib/Files.jyt'
verify = ->(dir) { Open3.capture3(env, HEY_RUN_BIN, root + '/tools/jyt_abi_id.jyt', '--verify', chdir: dir) }
failures = []

Dir.mktmpdir('hey-abi-id') do |dir|
  FileUtils.mkdir_p(dir + '/runtime')
  FileUtils.cp(Dir[root + '/runtime/*.h'] + [root + '/runtime/jyt_abi_probe.c', root + '/runtime/jyt_abi_id.json'], dir + '/runtime')
  FileUtils.cp_r(root + '/stdlib', dir + '/stdlib')
  _, stderr, status = verify.call(dir)
  failures << "the committed id does not verify: #{stderr.lines.first.to_s.strip}" unless status.success?
  original = File.read(dir + '/' + files_rel)
  target_line = original.lines.find { |l| l.include?('extern fn ') && !l.include?('= unlowered') }
  abort 'missing lowered extern fn in Files.jyt' unless target_line
  target_sym = target_line[/=\s*([A-Za-z0-9_]+)\(/, 1]
  mutants = {
    'an export removed' => ->(text) { text.lines.reject { |l| l.include?(target_sym) }.join },
    'an export re-signed' => ->(text) {
      text.lines.map do |l|
        if l.include?(target_sym)
          l.sub(/->\s*(i64|boxed|bool|str|bytes|void)[ \t]*$/) { $1 == 'i64' ? '-> boxed' : '-> i64' }
        else
          l
        end
      end.join
    }
  }
  mutants.each do |label, mutate|
    File.write(dir + '/' + files_rel, mutate.call(original))
    _, stderr, status = verify.call(dir)
    failures << "#{label} still verifies" if status.success? || !stderr.include?('runtime/jyt_abi_id.h is stale')
  end
end
abort "abi id covers exports FAIL\n" + failures.join("\n") unless failures.empty?
puts 'abi id covers exports PASS: the id verifies, and a removed or re-signed runtime export makes it stale'
