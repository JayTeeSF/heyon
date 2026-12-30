# Phase 3 Formal Verification (L4 Deductive SMT Engine & Flagship Proofs) test suite.
# Verifies:
#   1. `tools/hey_prove.hey --flagship` proves 100% of all 3 flagship suites (21/21) via Z3 with 0 falsified/unknown/vacuous
#   2. Deterministic content-addressed proof cache (`<sha256>.json`) yields 21/21 cache hits on second run
#   3. Changing `--rlimit` invalidates cache keys deterministically; `--no-cache` bypasses cache
#   4. Valid canonical `heyon-verify-receipt-v1` JSON emitted via `--json` and `--receipt FILE`
#   5. `--negative-control` catches broken interval arithmetic (`falsified` + mathematically verified counterexample),
#      broken `div_safe` (`a == INT64_MIN, d == -1`), and contradictory preconditions (`vacuous`, never `proved`)

require 'json'
require 'open3'
require 'fileutils'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
MAIN_ROOT = File.expand_path('../..', ROOT)

def find_existing(*candidates)
  candidates.compact.find { |p| !p.empty? && File.exist?(p) }
end

HEY_FULL = find_existing(
  ENV['HEY_RUN_FULL'],
  File.join(ROOT, 'build', 'hey-full'),
  File.join(MAIN_ROOT, 'build', 'hey-full')
)
HEY_PIPELINE = find_existing(
  ENV['HEY_PIPELINE_BIN'],
  File.join(ROOT, 'build', 'hey-selfc-pipeline-product'),
  File.join(MAIN_ROOT, 'build', 'hey-selfc-pipeline-product'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline'),
  File.join(MAIN_ROOT, 'build', 'hey-selfc-pipeline')
)
HEY_ROOT = find_existing(
  ENV['HEY_ROOT'],
  File.exist?(File.join(ROOT, 'build', 'hey-full')) ? ROOT : nil,
  File.exist?(File.join(MAIN_ROOT, 'build', 'hey-full')) ? MAIN_ROOT : nil,
  ROOT
)

def need(ok, msg)
  raise "FAIL: #{msg}" unless ok
end

need(HEY_FULL && File.executable?(HEY_FULL), "hey-full launcher not found (checked #{ROOT}/build and #{MAIN_ROOT}/build)")
need(HEY_PIPELINE && File.executable?(HEY_PIPELINE), 'hey-selfc-pipeline binary not found')

def run_prove(*args)
  env = {
    'HEY_ROOT' => HEY_ROOT,
    'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'HEY_PIPELINE_BIN' => HEY_PIPELINE,
    'HEY_RUN_FULL' => HEY_FULL
  }
  cmd = [HEY_FULL, File.join(ROOT, 'tools', 'hey_prove.hey'), *args]
  Open3.capture3(env, *cmd, chdir: ROOT)
end

EXPECTED_THEOREMS = %w[
  hir_join_sound_left
  hir_join_sound_right
  hir_intersect_strict_sound
  hir_intersect_strict_disjoint_empty
  hir_add_sound
  hir_subtract_sound
  hir_multiply_sound
  hir_negate_sound
  hir_negate_i64_min_widening
  hir_fits_i64_sound
  hir_div_safe_sound
  hir_bounds_safe_sound
  nt_gcd_step_invariant
  nt_sieve_bounds_invariant
  nt_fibonacci_nonneg_induction
  json_pure_depth_termination
  pkg_semver_compare_reflexive
  pkg_semver_compare_antisymmetric
  pkg_semver_compare_transitive
  pkg_semver_compare_total
  pkg_resolver_backtrack_termination
].freeze

Dir.mktmpdir('hey-phase3-z3-test') do |tmp|
  cache_dir = File.join(tmp, 'proof-cache')
  flagship_receipt_path = File.join(tmp, 'flagship_receipt.json')
  neg_receipt_path = File.join(tmp, 'neg_receipt.json')

  # 1. Cold flagship run
  out1, err1, st1 = run_prove('--flagship', '--json', '--cache-dir', cache_dir, '--receipt', flagship_receipt_path)
  need(st1.success?, "cold --flagship exited #{st1.exitstatus}: #{err1}\n#{out1}")
  doc1 = JSON.parse(out1)
  need(File.file?(flagship_receipt_path), 'flagship receipt file was not written')
  receipt1 = JSON.parse(File.read(flagship_receipt_path))

  need(receipt1['schema'] == 'heyon-verify-receipt-v1', "unexpected receipt schema: #{receipt1['schema']}")
  need(receipt1['level'] == 'L4', "unexpected receipt level: #{receipt1['level']}")
  need(receipt1['status'] == 'proved', "expected proved, got #{receipt1['status']}")
  need(receipt1['solver'] == 'z3', "expected solver z3, got #{receipt1['solver']}")
  need(receipt1['solver_version'].to_s.include?('Z3 version'), "unexpected solver_version: #{receipt1['solver_version']}")
  need(receipt1['rlimit'] == 500_000, "expected default rlimit 500000, got #{receipt1['rlimit']}")
  need(receipt1['total'] == EXPECTED_THEOREMS.length, "expected #{EXPECTED_THEOREMS.length} theorems, got #{receipt1['total']}")
  need(receipt1['proved'] == EXPECTED_THEOREMS.length, "expected #{EXPECTED_THEOREMS.length} proved, got #{receipt1['proved']}")
  need(receipt1['falsified'] == 0 && receipt1['unknown'] == 0 && receipt1['vacuous'] == 0,
       "expected 0 falsified/unknown/vacuous, got #{receipt1.slice('falsified', 'unknown', 'vacuous')}")
  need(receipt1['cache_hits'] == 0 && receipt1['cache_misses'] == EXPECTED_THEOREMS.length,
       "expected cold cache (0 hits, #{EXPECTED_THEOREMS.length} misses), got hits=#{receipt1['cache_hits']} misses=#{receipt1['cache_misses']}")
  need(doc1['proved'] == receipt1['proved'] && doc1['solver_version'] == receipt1['solver_version'],
       'stdout --json and --receipt disagree')

  names1 = receipt1['theorems'].map { |t| t['name'] }
  need(names1 == EXPECTED_THEOREMS, "theorem list mismatch:\n  got:      #{names1}\n  expected: #{EXPECTED_THEOREMS}")
  receipt1['theorems'].each do |t|
    need(t['status'] == 'proved', "theorem #{t['name']} not proved: #{t['status']}")
    need(t['cached'] == false, "cold theorem #{t['name']} unexpectedly cached")
    need(t['counterexample'].nil?, "proved theorem #{t['name']} should have nil counterexample")
    need(t['smt_sha256'].is_a?(String) && t['smt_sha256'].match?(/\A[0-9a-f]{64}\z/),
         "invalid smt_sha256 for #{t['name']}: #{t['smt_sha256']}")
  end

  %w[stdlib/HeyIntRanges.hey stdlib/NumberTheory.hey stdlib/Json.hey stdlib/Packages.hey].each do |src|
    h = receipt1.dig('source_hashes', src)
    need(h.is_a?(String) && h.match?(/\A[0-9a-f]{64}\z/), "missing valid source_hash for #{src}")
  end

  cache_files = Dir.glob(File.join(cache_dir, '*.json'))
  need(cache_files.length == EXPECTED_THEOREMS.length,
       "expected #{EXPECTED_THEOREMS.length} cache files, found #{cache_files.length}")
  cache_files.each do |cf|
    need(File.basename(cf, '.json').match?(/\A[0-9a-f]{64}\z/), "non-sha256 cache filename: #{cf}")
  end

  # 2. Warm flagship run -> 100% cache hit
  out2, err2, st2 = run_prove('--flagship', '--json', '--cache-dir', cache_dir)
  need(st2.success?, "warm --flagship exited #{st2.exitstatus}: #{err2}\n#{out2}")
  doc2 = JSON.parse(out2)
  need(doc2['status'] == 'proved' && doc2['proved'] == EXPECTED_THEOREMS.length, 'warm run did not prove all theorems')
  need(doc2['cache_hits'] == EXPECTED_THEOREMS.length && doc2['cache_misses'] == 0,
       "expected 100% cache hits, got hits=#{doc2['cache_hits']} misses=#{doc2['cache_misses']}")
  doc2['theorems'].each_with_index do |t, idx|
    need(t['cached'] == true, "warm theorem #{t['name']} was not a cache hit")
    need(t['smt_sha256'] == receipt1['theorems'][idx]['smt_sha256'], "smt_sha256 drift for #{t['name']}")
  end

  # 3. Different --rlimit must invalidate cache deterministically
  out3, err3, st3 = run_prove('--flagship', '--json', '--rlimit', '600000', '--cache-dir', cache_dir)
  need(st3.success?, "rlimit=600000 --flagship exited #{st3.exitstatus}: #{err3}\n#{out3}")
  doc3 = JSON.parse(out3)
  need(doc3['rlimit'] == 600_000, "expected rlimit 600000, got #{doc3['rlimit']}")
  need(doc3['proved'] == EXPECTED_THEOREMS.length, 'rlimit=600000 did not prove all theorems')
  need(doc3['cache_hits'] == 0 && doc3['cache_misses'] == EXPECTED_THEOREMS.length,
       "rlimit change failed to miss cache: hits=#{doc3['cache_hits']} misses=#{doc3['cache_misses']}")

  # 4. --no-cache must bypass warm cache
  out4, err4, st4 = run_prove('--flagship', '--json', '--no-cache', '--cache-dir', cache_dir)
  need(st4.success?, "--no-cache --flagship exited #{st4.exitstatus}: #{err4}\n#{out4}")
  doc4 = JSON.parse(out4)
  need(doc4['cache_enabled'] == false, 'expected cache_enabled=false')
  need(doc4['cache_hits'] == 0 && doc4['cache_misses'] == EXPECTED_THEOREMS.length,
       "--no-cache unexpectedly hit cache: hits=#{doc4['cache_hits']}")

  # 5. Negative controls (--negative-control)
  out5, err5, st5 = run_prove('--negative-control', '--no-cache', '--json', '--receipt', neg_receipt_path)
  need(st5.success?, "--negative-control exited #{st5.exitstatus}: #{err5}\n#{out5}")
  neg_doc = JSON.parse(out5)
  need(File.file?(neg_receipt_path), 'negative-control receipt not written')
  need(neg_doc['schema'] == 'heyon-verify-receipt-v1' && neg_doc['level'] == 'L4', 'invalid negative-control receipt schema')
  need(neg_doc['status'] == 'negative_controls_passed', "unexpected negative-control status: #{neg_doc['status']}")
  need(neg_doc['negative_controls_passed'] == 3 && neg_doc['negative_controls_failed'] == 0,
       "expected 3/3 negative controls passed, got #{neg_doc.slice('negative_controls_passed', 'negative_controls_failed')}")

  by_name = neg_doc['negative_controls'].each_with_object({}) { |r, h| h[r['name']] = r }

  # 5a. Broken subtract interval counterexample check
  sub_nc = by_name['neg_broken_subtract_interval']
  need(sub_nc && sub_nc['status'] == 'falsified' && sub_nc['matched'] == true,
       "neg_broken_subtract_interval failed: #{sub_nc}")
  cex_sub = sub_nc['counterexample']
  need(cex_sub.is_a?(Hash) && %w[l1 u1 l2 u2 x y].all? { |k| cex_sub[k].is_a?(Integer) },
       "invalid subtract counterexample: #{cex_sub}")
  l1, u1, l2, u2, x, y = cex_sub.values_at('l1', 'u1', 'l2', 'u2', 'x', 'y')
  need(l1 <= x && x <= u1 && l2 <= y && y <= u2, "subtract counterexample violates preconditions: #{cex_sub}")
  broken_holds = (l1 - l2 <= x - y) && (x - y <= u1 - u2)
  need(!broken_holds, "subtract counterexample did not actually falsify broken bound: #{cex_sub}")

  # 5b. Broken div_safe allowing d == -1 with a == i64_min
  div_nc = by_name['neg_broken_div_safe_i64_min']
  need(div_nc && div_nc['status'] == 'falsified' && div_nc['matched'] == true,
       "neg_broken_div_safe_i64_min failed: #{div_nc}")
  cex_div = div_nc['counterexample']
  need(cex_div.is_a?(Hash) && cex_div['a'] == -9_223_372_036_854_775_808 && cex_div['d'] == -1,
       "expected a=INT64_MIN, d=-1 counterexample, got: #{cex_div}")

  # 5c. Vacuous precondition MUST return vacuous, NEVER proved
  vac_nc = by_name['neg_vacuous_precondition']
  need(vac_nc && vac_nc['status'] == 'vacuous' && vac_nc['matched'] == true,
       "neg_vacuous_precondition failed: #{vac_nc}")

  puts "PASS: Phase 3 L4 Z3 deductive verifier (#{receipt1['solver_version']}): " \
       "#{receipt1['proved']}/#{receipt1['total']} flagship theorems proved, " \
       "#{doc2['cache_hits']}/#{doc2['total']} cache hits on warm run, " \
       "3/3 negative controls verified (sub cex=#{JSON.generate(cex_sub)}, div cex=#{JSON.generate(cex_div)}, vacuous=vacuous)"
end
