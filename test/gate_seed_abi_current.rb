#!/usr/bin/env ruby
# The committed C seed is written for this checkout's runtime ABI: its manifest's typed toolchain.abi_id equals the
# id tools/jyt_abi_id.jyt computes (and verifies runtime/jyt_abi_id.h against). One update job writes the manifest
# and the units' C together, so the typed manifest field is the check. A seed written before a runtime export was
# added, removed or re-signed fails here, in make test, instead of at the link of a seed build. Negative controls:
# a manifest naming another id, and a runtime that moved to another id, are each refused.
#
#   ruby test/gate_seed_abi_current.rb [<seed dir>]
require 'json'
require 'open3'
require 'tmpdir'
require 'fileutils'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))

root = File.expand_path('..', __dir__)
seed = File.expand_path(ARGV[0] || ENV.fetch('SEED', root + '/seed'))

# The runtime's ABI id, from the id tool's verified result fields (key=value, space separated).
clean = ENV.keys.grep(/\A(HEY|HTGZ)_/).to_h { |key| [key, nil] }
out, err, status = Open3.capture3(clean.merge('JYT_ROOT' => root, 'JYT_STDLIB_PATH' => root + '/stdlib'),
                                  HEY_RUN_BIN, root + '/tools/jyt_abi_id.jyt', '--verify', chdir: root)
abort("seed abi: tools/jyt_abi_id.jyt --verify failed: #{(out + err)[-400, 400] || out + err}") unless status.success?
fields = out.lines.last.to_s.split(' ').map { |field| field.split('=', 2) }.select { |pair| pair.length == 2 }.to_h
id = fields['abi_id'].to_s
abort('seed abi: the id tool reported no 64-hex abi_id') unless id.length == 64 && id.delete('0-9a-f').empty?

# Returns the reasons the seed does not match the runtime id (empty when it is current).
def stale(seed, id)
  manifest = JSON.parse(File.read(seed + '/manifest.json'))
  recorded = manifest.dig('toolchain', 'abi_id')
  recorded == id ? [] : ["manifest abi_id #{recorded.inspect} is not the runtime's #{id}"]
end

failures = stale(seed, id).map { |reason| 'committed seed: ' + reason }
other = id.tr('0-9a-f', '1-9a-f0')
Dir.mktmpdir('hey-seed-abi') do |dir|
  # A manifest naming another runtime's id.
  forged = JSON.parse(File.read(seed + '/manifest.json'))
  forged['toolchain']['abi_id'] = other
  File.write(dir + '/manifest.json', JSON.generate(forged))
  failures << 'a manifest naming another ABI id is accepted' if stale(dir, id).empty?
end
# A runtime that moved on after the seed was written.
failures << 'a seed for another runtime ABI id is accepted' if stale(seed, other).empty?

if failures.empty?
  puts "seed abi PASS: the committed seed's manifest names the runtime ABI id #{id[0, 16]}...; 2 negative controls refused"
else
  failures.each { |failure| warn 'seed abi: ' + failure }
  warn 'seed abi FAIL: regenerate the seed with make update-seed'
  exit 1
end
