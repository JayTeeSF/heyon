#!/usr/bin/env ruby
# Audit exclusions by executing the production census on isolated driver copies.
require 'tmpdir'
require 'fileutils'
require 'open3'

root = File.expand_path('..', __dir__)
tmpdir = File.writable?(Dir.tmpdir) ? Dir.tmpdir : File.join(root, 'build/tmp')
FileUtils.mkdir_p(tmpdir)
isolated_dirs = %w[.git build test tools stdlib]
Dir.mktmpdir('hey-cruft-classification-', tmpdir) do |work|
  Dir.children(root).each do |entry|
    next if isolated_dirs.include?(entry)
    File.symlink(File.join(root, entry), File.join(work, entry))
  end
  %w[test tools stdlib].each { |dir| Dir.mkdir(File.join(work, dir)) }
  %w[gate_cruft_ratchet.sh cruft_budget.tsv].each do |name|
    FileUtils.cp(File.join(root, 'test', name), File.join(work, 'test', name))
  end
  Dir.children(File.join(root, 'tools')).each do |entry|
    from = File.join(root, 'tools', entry)
    to = File.join(work, 'tools', entry)
    if entry == 'hey_selfc_pipeline.hey'
      FileUtils.cp(from, to)
    else
      File.symlink(from, to)
    end
  end
  Dir.children(File.join(root, 'stdlib')).each do |entry|
    from = File.join(root, 'stdlib', entry)
    to = File.join(work, 'stdlib', entry)
    if entry == 'JytHir.hey'
      FileUtils.cp(from, to)
    else
      File.symlink(from, to)
    end
  end
  pipeline = File.join(work, 'tools/jyt_selfc_pipeline.jyt')
  other = File.join(work, 'stdlib/JytHir.jyt')
  baseline = File.read(pipeline)
  driver = File.read(other)
  count = lambda do
    out, err, status = Open3.capture3({ 'TMPDIR' => tmpdir }, 'bash', File.join(work, 'test/gate_cruft_ratchet.sh'), '--report')
    abort "census failed: #{out}#{err}" unless status.success?
    Integer(out[/env-switch\s+count=(\d+)/, 1] || abort("missing census: #{out}"))
  end
  check = lambda do |name, expected|
    actual = count.call
    abort "#{name}: env-switch count #{actual}, expected #{expected}" unless actual == expected
    puts "cruft_classification #{name}=PASS count=#{actual}"
  end
  committed_budget = File.readlines(File.join(root, 'test/cruft_budget.tsv')).filter_map do |line|
    fields = line.split
    Integer(fields[1]) if fields[0] == 'env-switch'
  end.fetch(0)
  check.call('committed-retirement-budget', committed_budget)
  inject = lambda do |name, path, source, variable|
    File.write(path, source + "\nfn injected_escape()\n  return Env.default('#{variable}', 'legacy')\nend\n")
    check.call(name, committed_budget + 1)
    File.write(path, source)
  end
  inject.call('unknown-escape-is-counted', pipeline, baseline, 'HEY_UNKNOWN_LOWERING_ESCAPE')
  inject.call('similar-name-escape-is-counted', pipeline, baseline, 'HEY_VERIFY_EACH_PASS_ESCAPE')
  inject.call('retired-driver-verifier-is-counted', other, driver, 'HEY_VERIFY_EACH_PASS')
  inject.call('retired-pipeline-verifier-is-counted', pipeline, baseline, 'HEY_VERIFY_EACH_PASS')
  inject.call('retired-pipeline-corruption-is-counted', pipeline, baseline, 'HEY_VIOLATE_LOWER_MIR_OUTPUT')
  inject.call('corruption-at-other-site-is-counted', other, driver, 'HEY_VIOLATE_LOWER_MIR_OUTPUT')
end
