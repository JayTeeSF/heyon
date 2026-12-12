#!/usr/bin/env ruby
require 'json'
require 'open3'
require 'timeout'
require 'fileutils'
OUT = File.expand_path(ARGV.fetch(0))
ENVIRONMENT = ENV.to_h.reject { |key, _| key.start_with?('HEY_') }
DIAGNOSTIC = "hey error: raw String ABI: embedded NUL cannot cross a C-string boundary\n"
RECEIPTS = []
def observe(binary, arguments)
  env = ENVIRONMENT.merge('JYT_RC_ASSERT' => '1', 'JYT_ALLOC_STATS' => '1')
  stdout, stderr, status = Timeout.timeout(15) { Open3.capture3(env, File.join(OUT, binary), *arguments, unsetenv_others: true) }
  ledger = stdout.lines.find { |line| line.start_with?('LEDGER ') }
  stats = ledger ? JSON.parse(ledger.delete_prefix('LEDGER ')) : {}
  row = { binary: binary, arguments: arguments, status: status.exitstatus, stdout: stdout, stderr: stderr, stats: stats }
  RECEIPTS << row
  row
end
def check(row, effects, summary, error)
  stdout = row.fetch(:stdout)
  stop = stdout.index(/RESULT |ERROR |BORROW PASS/)
  row[:okay] = row[:status] == 0 && stdout[0...stop] == effects && stdout.include?(summary) && row[:stderr].split('JYT_ALLOC_STATS ').first.to_s == (error ? DIAGNOSTIC : '') && row[:stats]['boxes_live'] == 0
end
def finish(name, start)
  rows = RECEIPTS[start..]
  File.write(File.join(OUT, name + '-cases.json'), JSON.pretty_generate(rows) + "\n")
  failed = rows.reject { |row| row[:okay] }
  puts "#{rows.length - failed.length}/#{rows.length} #{name} controls passed"
  raise JSON.pretty_generate(failed.first(3)) unless failed.empty?
end
start = RECEIPTS.length
expected = { 'direct' => [41, "CALLEE\n"], 'initialized' => [41, "CALLEE\n"], 'prefix_args' => [17, "PREFIX\nLATER\nOUTER\n"], 'nested' => [17, "CALLEE\nLATER\nOUTER\n"], 'arithmetic' => [44, "PREFIX\nCALLEE\n"], 'loop' => [2, "CALLEE\nCALLEE\n"], 'condition_loop' => [55, "CALLEE\n"], 'short_skip' => [31, ''], 'short_take' => [32, "CALLEE\n"], 'boxed' => [41, "CALLEE\n"] }
%w[plain nul empty int bool nil].product(%w[probe recovery]).each do |mode, recovery|
  expected.each do |name, (valid_result, valid_effects)|
    bad = mode == 'nul' && name != 'short_skip'
    effects = bad ? (%w[prefix_args arithmetic].include?(name) ? "PREFIX\n" : '') : valid_effects
    result = bad ? (recovery == 'recovery' ? -1 : 0) : valid_result
    check(observe('cases-probe.bin', [name, mode, recovery]), effects, "RESULT #{result} ERROR #{bad ? 1 : 0}\n", bad)
  end
end
finish('native-context', start)
start = RECEIPTS.length
%w[user runtime box store].product(%w[plain nul empty], %w[probe recovery]).each do |name, mode, recovery|
  bad = mode == 'nul'
  effects = bad ? '' : "CALLEE\n" + { 'user' => "OUTER\n", 'runtime' => '', 'box' => "BRIDGE\nOUTER\n", 'store' => "STORED\nOUTER\n" }.fetch(name)
  result = name == 'runtime' || (bad && recovery == 'recovery') ? -1 : bad ? 0 : 17
  box = name == 'runtime' && !bad ? 1 : 0
  check(observe('cross-frame-probe.bin', [name, mode, recovery]), effects, "RESULT #{result} NONNULL #{box} EMPTY_STRING #{box} ERROR #{bad ? 1 : 0}\n", bad)
end
finish('cross-frame', start)
start = RECEIPTS.length
%w[borrow own raw box owned].product(%w[plain nul], %w[null empty], %w[0 1], %w[probe recovery]).each do |name, mode, value, branch, recovery|
  bad = mode == 'nul' && branch == '1'
  direct = %w[borrow own].include?(name)
  effects = bad ? '' : (branch == '1' ? "OUTER\n" : '') + (direct ? '' : name == 'box' ? "BRIDGE\nOUTER\n" : "OUTER\n")
  result = direct || (bad && recovery == 'recovery') ? -1 : bad ? 0 : 17
  nonnull = direct && !bad ? 1 : 0
  check(observe('nullable-success-probe.bin', [name, mode, value, branch, recovery]), effects, "RESULT #{result} NONNULL #{nonnull} EMPTY #{nonnull} ERROR #{bad ? 1 : 0} INGRESS 0\n", bad)
end
finish('nullable-success', start)
start = RECEIPTS.length
%w[thread pooled].product(%w[plain nul], %w[probe recovery]).each do |engine, mode, recovery|
  bad = mode == 'nul'
  check(observe('actor-bound-probe.bin', [engine, mode, recovery]), bad ? '' : "CALLEE\n", "ERROR #{bad ? 1 : 0} STATE 1\n", bad)
end
finish('actor-bound', start)
start = RECEIPTS.length
%w[direct later].product(%w[plain nul]).each do |name, mode|
  bad = mode == 'nul'
  effects = bad ? '' : name == 'direct' ? "CALLEE\n" : "borrowed\n"
  row = observe('borrow-probe.bin', [name, mode])
  check(row, effects, "BORROW PASS\n", bad)
  row[:okay] &&= row[:stats]['node_borrow_begins'] == row[:stats]['node_borrow_ends']
end
finish('borrow', start)
start = RECEIPTS.length
%w[plain nul].product(%w[probe recovery]).each do |mode, recovery|
  bad = mode == 'nul'
  check(observe(bad ? 'entry-nul-probe.bin' : 'entry-probe.bin', [mode, recovery]), bad ? '' : "CALLEE\n", "ERROR #{bad ? 1 : 0}\n", bad)
end
finish('entry', start)
if File.exist?(File.join(OUT, 'local-raw-probe.bin'))
  start = RECEIPTS.length
  %w[local-raw store-raw display-raw interpolation-raw concat-raw path-raw index-raw return-only-raw return-before-raw].product(%w[plain nul], %w[probe recovery]).each do |name, mode, recovery|
    bad = mode == 'nul'
    effects = (name == 'return-before-raw' ? "CALLEE\n" : '') + (bad ? '' : (name == 'display-raw' ? "plain\n" : '') + "CALLEE\n")
    result = bad ? (recovery == 'recovery' ? -1 : 0) : 41
    check(observe(name + '-probe.bin', [mode, recovery]), effects, "RESULT #{result} ERROR #{bad ? 1 : 0}\n", bad)
  end
  finish('body-seams', start)
end

start = RECEIPTS.length
row = observe('borrow-probe.bin', ['direct', 'stale'])
check(row, "CALLEE\n", "BORROW PASS\n", false)
row[:okay] &&= row[:stats]['node_borrow_begins'] == row[:stats]['node_borrow_ends']
finish('stale-borrow', start)
start = RECEIPTS.length
%w[property shadow foriter forbody tail-positive].product(%w[plain nul], %w[probe recovery]).each do |name, mode, recovery|
  bad = mode == 'nul'
  effects = (name == 'property' ? "1\n" : '') + (bad ? '' : "CALLEE\n" + (name == 'foriter' ? "41\n" : ''))
  result = bad ? (recovery == 'recovery' ? -1 : 0) : 41
  check(observe(name + '-probe.bin', [mode, recovery]), effects, "RESULT #{result} ERROR #{bad ? 1 : 0}\n", bad)
end
finish('context-owner', start)
start = RECEIPTS.length
# An owned callable invocation: success (logical nil included) reaches the raw callee; the entry's
# rejected conversion answers NULL after its one diagnostic and the caller leaves before any effect.
# A nullable boxed parameter keeps its ordinary preflight and diagnostic. Withdrawing only the boxed
# NULL guard lets the rejected NULL be formatted and reach the callee.
NIL_TEXT = ENV.fetch('CHECKED_CSTR_NIL_TEXT', 'nil')
%w[subject ingress].product(%w[plain nil nul], %w[probe recovery]).each do |name, mode, recovery|
  bad = mode == 'nul'
  shown = mode == 'plain' ? (name == 'subject' ? 'ok' : 'plain') : NIL_TEXT
  effects = bad ? '' : "CALLEE\n#{shown}\n"
  result = bad ? (recovery == 'recovery' ? -1 : 0) : (name == 'subject' ? 41 : 43)
  row = observe('owned-invocation-probe.bin', [name, mode, recovery])
  check(row, effects, "RESULT #{result} ERROR #{bad ? 1 : 0}\n", bad)
  row[:okay] &&= row[:stdout].include?("INVOCATIONS #{name == 'subject' ? 1 : 0}\n")
end
finish('owned-invocation', start)
start = RECEIPTS.length
row = observe('owned-invocation-withdrawn-probe.bin', %w[subject nul probe])
row[:okay] = row[:status] == 0 && row[:stdout].start_with?("CALLEE\n") && row[:stdout].include?("INVOCATIONS 1\n") && row[:stderr].split('JYT_ALLOC_STATS ').first.to_s == DIAGNOSTIC && row[:stats]['boxes_live'] == 0
finish('owned-invocation-guard-withdrawal', start)
