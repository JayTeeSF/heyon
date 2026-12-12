#!/usr/bin/env ruby
# frozen_string_literal: true

# Regression suite for:
# - [000.100] Slice 2: :dotted receiver calls & exposes * / exposes name facade re-exports count as used imports (0 false-positive [unused_import])
# - [000.100] Slice 3: Resolved user `infix:` operator imports lower to `hir_call` (preserving parser precedence, forms narrowing, & ambiguity refusal)
# - [000.84] HIR slice: `String + Value` types as `String` in JytHirTypes.operator_result (eliminating HeyStr -> HeyValue* -> HeyStr ping-pong boxing)

require 'fileutils'
require 'open3'
require 'tmpdir'
require_relative 'support/llvm_intrinsic_abi'

ROOT = File.expand_path('..', __dir__)
HEY_BIN = File.join(ROOT, 'bin', 'hey')

OUT = if ENV['OUT'] && !ENV['OUT'].empty?
        File.expand_path(ENV['OUT'])
      else
        File.join(Dir.tmpdir, "hey-slice100-84-#{Process.pid}")
      end
FileUtils.rm_rf(OUT)
FileUtils.mkdir_p(OUT)

BASE_ENV = ENV.to_h.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
  'HEY_ROOT' => ROOT,
  'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
  'XDG_CACHE_HOME' => ENV.fetch('XDG_CACHE_HOME', File.join(OUT, 'xdg-cache')),
  'HEY_BUILD_CACHE' => ENV.fetch('HEY_BUILD_CACHE', File.join(OUT, 'hey-build')),
  'HEY_RC_ASSERT' => '1'
)

$total = 0
$passed = 0
$failures = []

def check(label, cond, detail = '')
  $total += 1
  if cond
    $passed += 1
    puts "  PASS: #{label}"
  else
    msg = detail.empty? ? label : "#{label} — #{detail}"
    $failures << msg
    puts "  FAIL: #{msg}"
  end
end

def run_hey(args, chdir: ROOT, extra_env: {})
  Open3.capture3(BASE_ENV.merge(extra_env), HEY_BIN, *args, chdir: chdir)
end

puts '=== 1. [000.100] Slice 2a: :dotted receiver imports & [unused_import] ==='
dir_2a = File.join(OUT, 'slice2a')
FileUtils.mkdir_p(dir_2a)
File.write(File.join(dir_2a, 'list_ext.hey'), <<~'HEY')
  import 'stdlib:Text'

  module ListExt
    fn first_with(items, prefix)
      for item in items
        if Text.starts_with?(item, prefix)
          return item
        end
      end
      return ''
    end

    fn unused_helper(x)
      return x
    end

    exposes first_with forms: [:dotted, :unqualified]
    exposes unused_helper forms: [:dotted, :unqualified]
  end
HEY

File.write(File.join(dir_2a, 'dotted_clean.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  import './list_ext.hey' exposing: [first_with] forms: [:dotted]

  program
    let words = ['alpha', '.dot', 'beta']
    says words.first_with('.')
  end
HEY

out, err, st = run_hey(['build', File.join(dir_2a, 'dotted_clean.hey'), '-o', File.join(dir_2a, 'dotted_clean_bin')])
run_out = st.success? ? `#{BASE_ENV.compact.map { |k, v| "#{k}=#{v}" }.join(' ')} #{File.join(dir_2a, 'dotted_clean_bin')}` : ''
check('2a-1: :dotted receiver call satisfies warnings deny: [:unused_import] and runs cleanly',
      st.success? && !err.include?('unused_import') && run_out == ".dot\n",
      "exit=#{st.exitstatus} err=#{err.inspect} out=#{run_out.inspect}")

File.write(File.join(dir_2a, 'dotted_partial_unused.hey'), <<~'HEY')
  import './list_ext.hey' exposing: [first_with, unused_helper] forms: [:dotted]

  program
    let words = ['alpha', '.dot']
    says words.first_with('.')
  end
HEY
_out2, err2, st2 = run_hey(['check', File.join(dir_2a, 'dotted_partial_unused.hey')])
check('2a-2: genuinely unused sibling import still warns [unused_import] while :dotted sibling does not',
      st2.success? && err2.include?('`unused_helper` is imported but never used') && !err2.include?('`first_with`'),
      "exit=#{st2.exitstatus} err=#{err2.inspect}")

puts '=== 2. [000.100] Slice 2b: exposes * and exposes name facade re-exports ==='
dir_2b = File.join(OUT, 'slice2b')
FileUtils.mkdir_p(dir_2b)
File.write(File.join(dir_2b, 'prelude.hey'), <<~'HEY')
  warnings deny: [:unused_import]

  module Prelude
    import 'stdlib:Text' exposing: [upper, trim]

    exposes *
  end
HEY
File.write(File.join(dir_2b, 'facade_use.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  import './prelude.hey' exposing: [upper, trim]

  program
    says '  ada  '.trim().upper()
  end
HEY

_po, pe, pst = run_hey(['check', File.join(dir_2b, 'prelude.hey')])
check('2b-1: prelude.hey with exposes * passes hey check under warnings deny: [:unused_import]',
      pst.success? && !pe.include?('unused_import'),
      "exit=#{pst.exitstatus} err=#{pe.inspect}")

_fo, fe, fst = run_hey(['build', File.join(dir_2b, 'facade_use.hey'), '-o', File.join(dir_2b, 'facade_use_bin')])
facade_out = fst.success? ? `#{File.join(dir_2b, 'facade_use_bin')}` : ''
check('2b-2: facade_use.hey builds & prints ADA with zero [unused_import] warnings',
      fst.success? && !fe.include?('unused_import') && facade_out == "ADA\n",
      "exit=#{fst.exitstatus} err=#{fe.inspect} out=#{facade_out.inspect}")

File.write(File.join(dir_2b, 'src_mod.hey'), <<~'HEY')
  module SrcMod
    fn alpha(x)
      return x + '!'
    end
    fn beta(x)
      return x + '?'
    end
    exposes alpha, beta
  end
HEY
File.write(File.join(dir_2b, 'selective_facade.hey'), <<~'HEY')
  module SelectiveFacade
    import './src_mod.hey' exposing: [alpha, beta]
    exposes alpha
  end
HEY
_so, se, sst = run_hey(['check', File.join(dir_2b, 'selective_facade.hey')])
check('2b-3: selective `exposes alpha` silences alpha but still warns [unused_import] on un-reexported beta',
      sst.success? && !se.include?('`alpha`') && se.include?('`beta` is imported but never used'),
      "exit=#{sst.exitstatus} err=#{se.inspect}")

File.write(File.join(dir_2b, 'wild_facade.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  module WildFacade
    import './src_mod.hey' exposing: [*]
    exposes *
  end
HEY
_wo, we, wst = run_hey(['check', File.join(dir_2b, 'wild_facade.hey')])
check('2b-4: wildcard `exposing: [*]` + `exposes *` facade passes warnings deny: [:unused_import]',
      wst.success? && !we.include?('unused_import'),
      "exit=#{wst.exitstatus} err=#{we.inspect}")

puts '=== 3. [000.100] Slice 3: Resolved user infix: operator imports ==='
dir_3 = File.join(OUT, 'slice3')
FileUtils.mkdir_p(dir_3)
File.write(File.join(dir_3, 'mathx.hey'), <<~'HEY')
  import 'stdlib:Math'

  module MathX
    fn power_mod(base, exponent)
      return Math.pow(base, exponent).to_i % 1000
    end

    exposes power_mod forms: [:qualified, :unqualified, :infix] infix: '**'
  end
HEY
File.write(File.join(dir_3, 'operator_import.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  import './mathx.hey' exposing: [power_mod]

  program
    says 2 + 2 ** 10
  end
HEY

_oo, oe, ost = run_hey(['build', File.join(dir_3, 'operator_import.hey'), '-o', File.join(dir_3, 'operator_import_bin')])
op_out = ost.success? ? `#{File.join(dir_3, 'operator_import_bin')}` : ''
check('3-1: operator_import.hey routes `2 + 2 ** 10` -> 26 with 0 [unused_import] warnings (LLVM native)',
      ost.success? && !oe.include?('unused_import') && op_out == "26\n",
      "exit=#{ost.exitstatus} err=#{oe.inspect} out=#{op_out.inspect}")

File.write(File.join(dir_3, 'combiner.hey'), <<~'HEY')
  module Combiner
    fn combine(left, right)
      return left - right
    end

    exposes combine infix: '+'
  end
HEY
File.write(File.join(dir_3, 'adopt_wild.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  import './combiner.hey' exposing: [*]

  program
    says combine(9, 4)
    says 9 + 4
    says 2 + 3 * 4
  end
HEY
_ao, ae, ast = run_hey(['build', File.join(dir_3, 'adopt_wild.hey'), '-o', File.join(dir_3, 'adopt_wild_bin')])
adopt_out = ast.success? ? `#{File.join(dir_3, 'adopt_wild_bin')}` : ''
check('3-3: wildcard import adopts `infix: "+"` while preserving `*` > `+` precedence (5, 5, -10)',
      ast.success? && !ae.include?('unused_import') && adopt_out == "5\n5\n-10\n",
      "exit=#{ast.exitstatus} err=#{ae.inspect} out=#{adopt_out.inspect}")

File.write(File.join(dir_3, 'unqualified_only.hey'), <<~'HEY')
  import './combiner.hey' exposing: [combine] forms: [:unqualified]

  program
    says combine(9, 4)
    says 9 + 4
  end
HEY
_uo, ue, ust = run_hey(['build', File.join(dir_3, 'unqualified_only.hey'), '-o', File.join(dir_3, 'unqualified_only_bin')])
unqual_out = ust.success? ? `#{File.join(dir_3, 'unqualified_only_bin')}` : ''
check('3-4: `forms: [:unqualified]` narrows away `:infix`, keeping `9 + 4 == 13` built-in',
      ust.success? && unqual_out == "5\n13\n",
      "exit=#{ust.exitstatus} err=#{ue.inspect} out=#{unqual_out.inspect}")

File.write(File.join(dir_3, 'mathx_facade.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  module MathXFacade
    import './mathx.hey' exposing: [power_mod]
    exposes *
  end
HEY
File.write(File.join(dir_3, 'facade_infix_use.hey'), <<~'HEY')
  warnings deny: [:unused_import]
  import './mathx_facade.hey' exposing: [power_mod]

  program
    says 3 ** 5
  end
HEY
_fio, fie, fist = run_hey(['build', File.join(dir_3, 'facade_infix_use.hey'), '-o', File.join(dir_3, 'facade_infix_bin')])
fi_out = fist.success? ? `#{File.join(dir_3, 'facade_infix_bin')}` : ''
check('3-5: `exposes *` facade preserves `infix:` metadata across re-export (`3 ** 5` -> 243)',
      fist.success? && !fie.include?('unused_import') && fi_out == "243\n",
      "exit=#{fist.exitstatus} err=#{fie.inspect} out=#{fi_out.inspect}")

File.write(File.join(dir_3, 'mathy.hey'), <<~'HEY')
  module MathY
    fn alt_pow(a, b)
      return a * b
    end
    exposes alt_pow forms: [:infix] infix: '**'
  end
HEY
File.write(File.join(dir_3, 'ambiguous_infix.hey'), <<~'HEY')
  import './mathx.hey' exposing: [power_mod]
  import './mathy.hey' exposing: [alt_pow]

  program
    says 2 ** 10
  end
HEY
_amo, ame, amst = run_hey(['check', File.join(dir_3, 'ambiguous_infix.hey')])
check('3-6: two imported bindings claiming the same infix operator in one scope fail closed',
      !amst.success?,
      "expected non-zero exit, got exit=#{amst.exitstatus} out=#{_amo.inspect} err=#{ame.inspect}")

puts '=== 4. [000.84] HIR Slice: String + Value -> String unboxed HeyStr concat ==='
dir_4 = File.join(OUT, 'slice84')
FileUtils.mkdir_p(dir_4)
File.write(File.join(dir_4, 'str_val_concat.hey'), <<~'HEY')
  fn format_kv(row)
    return 'id=' + row.id + ',name=' + row.name + ',ok=' + row.ok
  end

  program
    let acc = 0
    for i in 0..<100
      let s = format_kv({id: i, name: 'item', ok: true})
      set acc = acc + len(s)
    end
    says acc
  end
HEY

sv_bin = File.join(dir_4, 'str_val_concat_bin')
_svo, sve, svst = run_hey(['build', '--keep-ir', File.join(dir_4, 'str_val_concat.hey'), '-o', sv_bin])
sv_mod = svst.success? && File.exist?("#{sv_bin}.ll") ? LlvmIntrinsicAbi.probe_module("#{sv_bin}.ll") : nil
fn_f0 = sv_mod&.fn('hey_fn_u0_f0')
sv_run_out, sv_run_err, sv_run_st = if svst.success?
                                      Open3.capture3({ 'HEY_RC_ASSERT' => '1' }, sv_bin)
                                    else
                                      ['', 'build failed', svst]
                                    end
check('4-1: String + Value chain compiles & runs leak-free under HEY_RC_ASSERT=1',
      svst.success? && sv_run_st.success? && sv_run_out == "2290\n",
      "build_exit=#{svst.exitstatus} err=#{sve.inspect} run_out=#{sv_run_out.inspect} run_err=#{sv_run_err.inspect}")
check('4-2: format_kv(row) returns unboxed [2 x i64] HeyStr with ZERO @hey_llvm_string_box and ZERO @hey_llvm_add_value',
      !fn_f0.nil? &&
        fn_f0.return_type == '[2 x i64]' &&
        !fn_f0.calls?('hey_llvm_string_box') &&
        !fn_f0.calls?('hey_llvm_add_value') &&
        fn_f0.calls?('hey_llvm_string_append_owned'),
      "hey_fn_u0_f0 ret=#{fn_f0&.return_type.inspect} calls=#{fn_f0&.called_symbols.inspect}")

FileUtils.rm_rf(OUT) unless ENV['KEEP_OUT'] == '1'

puts "\nslice_100_and_84_hir_test: #{$passed}/#{$total} passed"
if $failures.any?
  warn "FAILURES (#{$failures.size}):"
  $failures.each { |f| warn "  - #{f}" }
  exit 1
end
