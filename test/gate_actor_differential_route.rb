#!/usr/bin/env ruby
# The actor and spawn programs of test/fixtures/differential, compiled on the structured route (HIR -> ordered MIR
# -> physical MIR -> LLVM -> native), print what the interpreter prints, exit as it exits and leave no box live.
# A refusal at any stage is a mismatch; nothing falls back. Where <name>.expected exists, both lanes must print it.
#
#   [PIPELINE=build/jyt-selfc-pipeline-product] [TOOLCHAIN=build/jyt-toolchain] [OUT=<dir>] ruby test/gate_actor_differential_route.rb [NAME ...]
# The route is test/support/structured_native_build.rb over test/lib/structured_route.sh; PIPELINE is a declared prerequisite.
require 'json'; require 'open3'; require 'fileutils'; require 'tmpdir'
require_relative 'support/structured_native_build'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))
root = File.expand_path('..', __dir__)
out = File.expand_path(ENV.fetch('OUT') { Dir.mktmpdir('actor-differential-route-') }); FileUtils.mkdir_p(out)
toolchain = File.expand_path(ENV.fetch('TOOLCHAIN', root+'/build/jyt-toolchain'))
abort "actor differential route FAIL: missing product toolchain #{toolchain} (run make)" unless File.executable?(toolchain)
names = %w[actor_batched_send_causal_order actor_body_print_and_for_range actor_failure_isolated actor_for_in_receive
  actor_mailbox_order_across_turns actor_ring_token actor_self_send_order_across_turns actor_send_indexed_payload
  actor_send_to_exiting_actor actor_sleep_then_send actor_sleep_turn_is_atomic actor_sleeping_turns_park
  actor_state_every_kind actor_state_map_update actor_string_state_concat sleep_boxed_operand spawn_ordinary_expression
  worker_checked_string_call actor_spawn_mailbox_ceiling
  int_division_truncates narrowed_int_local actor_supervise_arguments actor_supervise_stop_waits_for_child
  actor_state_update_in_place type_test_call_site_instances actor_index_read_out_of_range actor_spawn_argument_types actor_spawn_argument_types_nested actor_mutable_handle_local actor_sleep_inside_function_call
  actor_start_types_module_supervise local_from_unsolved_call_then_set parameter_widened_in_instance
  actor_tag_typed_compare actor_state_str_cycle]
names = ARGV unless ARGV.empty?
env = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge('JYT_ROOT'=>root, 'JYT_STDLIB_PATH'=>root+'/stdlib',
  'JYT_CACHE_HOME'=>out+'/cache', 'JYT_COMPILER_BUILD_DIR'=>out+'/build', 'HEY_SELFC_SEED_COMPILER'=>toolchain)
capture = ->(argv, extra={}) { Open3.capture3(env.merge(extra), 'timeout', '180', *argv, chdir:root) }
failures = []
names.each do |name|
  source = root+'/test/fixtures/differential/'+name+'.jyt'; stem = out+'/'+name
  ok, phase, detail = StructuredNativeBuild.build(source, stem + '.native', work: out + '/route')
  verdict = ok ? nil : "#{phase}: #{detail[0, 240]}"
  unless verdict
    native, native_err, ns = capture.([stem+'.native'], {'JYT_ALLOC_STATS'=>'1', 'JYT_RC_ASSERT'=>'1'})
    expected, expected_err, rs = capture.([HEY_RUN_BIN, source])
    # A program that fails exits before it prints its allocation statistics; it must fail with the same error.
    reason = expected_err.lines.find { |l| l.start_with?('hey error: ') }
    stats = native_err.lines.find { |l| l.start_with?('JYT_ALLOC_STATS ') }
    counts = stats && JSON.parse(stats.delete_prefix('JYT_ALLOC_STATS '))
    # Where <name>.expected exists it is the answer the language requires, and both lanes must print it (as in gate_differential_corpus).
    required = File.exist?(source.sub(/\.jyt\z/, '.expected')) ? File.read(source.sub(/\.jyt\z/, '.expected')) : nil
    verdict = if false then 'compile-and-run lane did not run'
              elsif required && expected != required then 'interpreter differs from .expected'
              elsif required && native != required then 'compiled differs from .expected'
              elsif native != expected then 'output differs'
              elsif ns.exitstatus != rs.exitstatus then "exit #{ns.exitstatus}, interpreter #{rs.exitstatus}"
              elsif rs.exitstatus != 0 then (reason && native_err.include?(reason) ? nil : 'failure differs')
              elsif !counts || counts['boxes_made'] != counts['boxes_retired'] || counts['boxes_live'] != 0 then 'boxes unbalanced'
              end
  end
  puts "#{name}: #{verdict || 'PASS'}"
  failures << name if verdict
end
abort "actor differential route: #{names.size - failures.size} of #{names.size} PASS; failed #{failures.join(',')}" unless failures.empty?
puts "actor differential route PASS #{names.size} of #{names.size}"
