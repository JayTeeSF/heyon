#!/usr/bin/env ruby
# frozen_string_literal: true

# Regression suite for [000.91] MIR Boxed-Fallback Optimization Warnings &
# Idiomatic Boundary / Guard Narrowing (JytHirInference -> JytMirPhysical -> JytMirLlvm).

require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'
require_relative 'support/llvm_intrinsic_abi'

ROOT = File.expand_path('..', __dir__)
JYT_BIN = File.join(ROOT, 'bin', 'hey')

failures = []
pass_count = 0

define_method(:check) do |label, cond, detail = ''|
  if cond
    pass_count += 1
  else
    msg = detail.to_s.empty? ? label : "#{label} -- #{detail}"
    warn "FAIL: #{msg}"
    failures << msg
  end
end

FORBIDDEN_TS_ANNOTATION = /:\s*(?:Int|Float|String|Bool|Bytes|Array|Object|Range|Callable|Actor|Value|Number|Any|number|string|boolean)\b/

all_diagnostic_outputs = []

run_hey = lambda do |*args, cache_home:|
  env = {
    'JYT_ROOT' => ROOT,
    'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'JYT_CACHE_HOME' => cache_home
  }
  out, err, st = Open3.capture3(env, JYT_BIN, *args, chdir: ROOT)
  all_diagnostic_outputs << err unless err.empty?
  [out, err, st]
end

Dir.mktmpdir('hey-warn-boxed-test-') do |tmp|
  cache_home = File.join(tmp, 'cache')
  FileUtils.mkdir_p(cache_home)

  # ==========================================================================
  # 1. Dynamic parameter in hot arithmetic loop: quiet by default, warns under
  #    --warn-boxed across check / build / run, exits 2 under --deny.
  # ==========================================================================
  unannotated_src = File.join(tmp, 'sum_dynamic.jyt')
  File.write(unannotated_src, <<~HEY)
    import 'stdlib:Text'
    import 'stdlib:Collections'

    fn sum_to(n)
      let acc = 0
      let i = 0
      while i < n
        set acc = acc + i
        set i = i + 1
      end
      return acc
    end

    program
      let trimmed = Text.trim('  ok  ')
      says trimmed + ':' + to_s(sum_to(10))
    end
  HEY

  _o, quiet_chk_err, quiet_chk_st = run_hey.call('check', unannotated_src, cache_home: cache_home)
  check('default hey check exits 0', quiet_chk_st.exitstatus == 0, quiet_chk_err)
  check('default hey check emits zero boxed_fallback warnings', !quiet_chk_err.include?('boxed_fallback'), quiet_chk_err)

  quiet_app = File.join(tmp, 'sum_dynamic_quiet')
  _o, quiet_bld_err, quiet_bld_st = run_hey.call('build', unannotated_src, '-o', quiet_app, cache_home: cache_home)
  check('default hey build exits 0', quiet_bld_st.exitstatus == 0, quiet_bld_err)
  check('default hey build emits zero boxed_fallback warnings', !quiet_bld_err.include?('boxed_fallback'), quiet_bld_err)

  run_out, run_err, run_st = run_hey.call(unannotated_src, cache_home: cache_home)
  check('default hey <file.jyt> exits 0 and runs', run_st.exitstatus == 0 && run_out == "ok:45\n", "out=#{run_out.inspect} err=#{run_err}")
  check('default hey <file.jyt> emits zero boxed_fallback warnings', !run_err.include?('boxed_fallback'), run_err)

  _o, wb_chk_err, wb_chk_st = run_hey.call('check', '--warn-boxed', unannotated_src, cache_home: cache_home)
  check('hey check --warn-boxed exits 0', wb_chk_st.exitstatus == 0, wb_chk_err)
  check(
    'hey check --warn-boxed formats file:line:col: warning[boxed_fallback]:',
    wb_chk_err.match?(/sum_dynamic\.jyt:7:\d+: warning\[boxed_fallback\]:/), # NOT-A-CITATION: expected diagnostic text.
    wb_chk_err
  )
  check(
    'hey check --warn-boxed explains dynamic fallback and gives idiomatic .to_i/.to_f tip',
    wb_chk_err.include?("parameter 'n'") && wb_chk_err.include?('tip:') && wb_chk_err.include?('.to_i'),
    wb_chk_err
  )
  check(
    'hey check --warn-boxed never warns on imported stdlib modules',
    wb_chk_err.lines.none? { |line| line.include?('stdlib/') && line.include?('boxed_fallback') },
    wb_chk_err
  )

  wb_app = File.join(tmp, 'sum_dynamic_wb')
  _o, wb_bld_err, wb_bld_st = run_hey.call('build', '--warn-boxed', unannotated_src, '-o', wb_app, cache_home: cache_home)
  check('hey build --warn-boxed exits 0 and writes executable', wb_bld_st.exitstatus == 0 && File.executable?(wb_app), wb_bld_err)
  check('hey build --warn-boxed emits warning[boxed_fallback]', wb_bld_err.include?('warning[boxed_fallback]:'), wb_bld_err)

  wb_run_out1, wb_run_err1, wb_run_st1 = run_hey.call('--warn-boxed', unannotated_src, cache_home: cache_home)
  check('hey --warn-boxed <file.jyt> cold run exits 0 with expected stdout', wb_run_st1.exitstatus == 0 && wb_run_out1 == "ok:45\n", wb_run_err1)
  check('hey --warn-boxed <file.jyt> cold run emits warning[boxed_fallback]', wb_run_err1.include?('warning[boxed_fallback]:'), wb_run_err1)

  wb_run_out2, wb_run_err2, wb_run_st2 = run_hey.call('--warn-boxed', unannotated_src, cache_home: cache_home)
  check('hey --warn-boxed <file.jyt> warm cached run replays warning[boxed_fallback]', wb_run_st2.exitstatus == 0 && wb_run_out2 == "ok:45\n" && wb_run_err2.include?('warning[boxed_fallback]:'), wb_run_err2)

  plain_after_wb_out, plain_after_wb_err, plain_after_wb_st = run_hey.call(unannotated_src, cache_home: cache_home)
  check('plain hey <file.jyt> after --warn-boxed stays quiet', plain_after_wb_st.exitstatus == 0 && plain_after_wb_out == "ok:45\n" && !plain_after_wb_err.include?('boxed_fallback'), plain_after_wb_err)

  _o, deny_chk_err, deny_chk_st = run_hey.call('check', '--deny', 'boxed_fallback', unannotated_src, cache_home: cache_home)
  check('hey check --deny boxed_fallback exits 2', deny_chk_st.exitstatus == 2, "exit=#{deny_chk_st.exitstatus} err=#{deny_chk_err}")
  check('hey check --deny boxed_fallback prints error[boxed_fallback]:', deny_chk_err.include?('error[boxed_fallback]:'), deny_chk_err)

  denied_app = File.join(tmp, 'sum_dynamic_denied')
  _o, deny_bld_err, deny_bld_st = run_hey.call('build', '--deny', 'boxed_fallback', unannotated_src, '-o', denied_app, cache_home: cache_home)
  check('hey build --deny boxed_fallback exits 2 and writes no binary', deny_bld_st.exitstatus == 2 && !File.exist?(denied_app), "exit=#{deny_bld_st.exitstatus} err=#{deny_bld_err}")

  _o, deny_run_err, deny_run_st = run_hey.call('--deny', 'boxed_fallback', unannotated_src, cache_home: cache_home)
  check('hey --deny boxed_fallback <file.jyt> exits 2', deny_run_st.exitstatus == 2 && deny_run_err.include?('error[boxed_fallback]:'), deny_run_err)

  _o, lr_allow_err, lr_allow_st = run_hey.call('check', '--warn-boxed', '--allow', 'boxed_fallback', unannotated_src, cache_home: cache_home)
  check('--warn-boxed followed by --allow boxed_fallback silences warning', lr_allow_st.exitstatus == 0 && !lr_allow_err.include?('boxed_fallback'), lr_allow_err)

  _o, lr_warn_err, lr_warn_st = run_hey.call('check', '--allow', 'boxed_fallback', '--warn-boxed', unannotated_src, cache_home: cache_home)
  check('--allow boxed_fallback followed by --warn-boxed re-enables warning', lr_warn_st.exitstatus == 0 && lr_warn_err.include?('warning[boxed_fallback]:'), lr_warn_err)

  # ==========================================================================
  # 2. Idiomatic Integer Narrowing (n.to_i, Int(n), is_int?, type(n) == 'int',
  #    Text.parse_int != nil) -> 0 warnings under --deny + native `add i64` IR!
  # ==========================================================================
  int_narrowed_src = File.join(tmp, 'int_narrowed.jyt')
  File.write(int_narrowed_src, <<~HEY)
    import 'stdlib:Text'

    fn sum_to_dot(n)
      let limit = to_s(n).to_i
      let acc = 0
      let i = 0
      while i < limit
        set acc = acc + i
        set i = i + 1
      end
      return acc
    end

    fn sum_to_ctor(n)
      let limit = Int(n)
      let acc = 0
      for i in 0..<limit
        set acc = acc + i
      end
      return acc
    end

    fn sum_guarded_pred(n)
      if is_int?(n)
        let acc = 0
        let i = 0
        while i < n
          set acc = acc + i
          set i = i + 1
        end
        return acc
      end
      return -1
    end

    fn sum_early_return(n)
      if type(n) != 'integer'
        return -2
      end
      let acc = 0
      let i = 0
      while i < n
        set acc = acc + i
        set i = i + 1
      end
      return acc
    end

    fn sum_parsed_text(raw)
      let parsed = Text.parse_int(to_s(raw))
      if parsed != nil
        let acc = 0
        let i = 0
        while i < parsed
          set acc = acc + i
          set i = i + 1
        end
        return acc
      end
      return -3
    end

    fn count_steps(n)
      let limit = to_i(n)
      let i = 0
      while i < limit
        set i = i + 1
      end
      return i
    end

    program
      let big = 2 ** 100
      let big_ok = sum_guarded_pred(-big) == 0 and sum_early_return(-big) == 0 and to_s(big).to_i == big and Text.parse_int(to_s(big)) == big
      if !big_ok
        fail 'BigInt narrowing mismatch'
      end
      says [
        sum_to_dot('10'),
        sum_to_ctor(10),
        sum_guarded_pred(10),
        sum_guarded_pred('skip'),
        sum_early_return(10),
        sum_early_return('skip'),
        sum_parsed_text('10'),
        sum_parsed_text('nope'),
        count_steps('10')
      ]
    end
  HEY

  int_app = File.join(tmp, 'int_narrowed_bin')
  _o, int_bld_err, int_bld_st = run_hey.call('build', '--deny', 'boxed_fallback', '--keep-ir', int_narrowed_src, '-o', int_app, cache_home: cache_home)
  check('int narrowed loops pass hey build --deny boxed_fallback with 0 warnings', int_bld_st.exitstatus == 0 && int_bld_err.empty?, int_bld_err)

  int_out, int_run_err, int_run_st = Open3.capture3(int_app)
  check('int narrowed binary produces exact expected output', int_run_st.exitstatus == 0 && int_out == "[45,45,45,-1,45,-2,45,-3,10]\n", "out=#{int_out.inspect} err=#{int_run_err}")

  int_mir_path = File.join(tmp, 'int_narrowed.mir')
  # Each phase consumes the previous phase's artifact: admit -> hir -> mir.
  run_hey.call('phase', 'admit', int_narrowed_src, '-o', int_mir_path + '.admitted', cache_home: cache_home)
  run_hey.call('phase', 'hir', int_mir_path + '.admitted', '-o', int_mir_path + '.hir', cache_home: cache_home)
  _o, int_mir_err, int_mir_st = run_hey.call('phase', 'mir', int_mir_path + '.hir', '-o', int_mir_path, cache_home: cache_home)
  check('hey phase mir succeeds on int_narrowed.jyt', int_mir_st.exitstatus == 0 && File.file?(int_mir_path), int_mir_err)
  int_mir_json = JSON.parse(File.read(int_mir_path), max_nesting: false)
  user_mir_fns = int_mir_json.fetch('functions').select { |fn| fn.dig('target', 'unit') == 0 && fn['target'] != int_mir_json['entry'] && fn['worker_of'].nil? }
  check('all 6 user int functions present in verified MIR', user_mir_fns.length == 6, "got #{user_mir_fns.length}")
  # f0..f4 preserve arbitrary-precision Int via unboxed managed_int (`mi_add` + `mi_less`/`i64_less`),
  # while f5 (`to_i(n)`) selects native `i64_add` and `i64_less`.
  user_mir_fns.each do |fn|
    fid = fn.dig('target', 'id')
    ops = fn.fetch('blocks').flat_map { |b| b.fetch('operations') }
    opcodes = ops.map { |op| op.dig('attributes', 'physical', 'opcode') }
    if fid == 5
      check("verified MIR fn f#{fid} selects i64_add and i64_less",
            opcodes.include?('i64_less'), opcodes.inspect)
    else
      check("verified MIR fn f#{fid} selects unboxed mi_add and unboxed int less",
            opcodes.include?('mi_add') && (opcodes.include?('mi_less') || opcodes.include?('i64_less')), opcodes.inspect)
    end
  end

  int_mod = LlvmIntrinsicAbi.probe_module("#{int_app}.ll")
  user_int_fns = (0..5).map { |fid| int_mod.fn("hey_fn_u0_f#{fid}") }
  check('all 6 user int functions emitted in LLVM IR', user_int_fns.all? { |f| !f.nil? }, 'missing @hey_fn_u0_f0..f5 in .ll')
  user_int_fns.each_with_index do |fn_ir, idx|
    next unless fn_ir
    if idx == 5
      check("int narrowed fn f#{idx} emits native add i64", fn_ir.inst?('add', type: 'i64'), fn_ir.insts.inspect)
    else
      check("int narrowed fn f#{idx} emits unboxed managed_int add", fn_ir.calls?('jyt_llvm_mi_add') || fn_ir.calls?('__hey_inl_mi_add'), fn_ir.called_symbols.inspect)
    end
    check("int narrowed fn f#{idx} emits unboxed int comparison", fn_ir.icmp?('slt', 'i64') || fn_ir.calls?('jyt_llvm_mi_less') || fn_ir.calls?('__hey_inl_mi_less'), fn_ir.icmps.inspect)
    check("int narrowed fn f#{idx} emits zero boxed jyt_llvm_add_value or jyt_llvm_value_less_i64 calls",
          !fn_ir.calls?('jyt_llvm_add_value') && !fn_ir.calls?('jyt_llvm_value_less_i64'), fn_ir.called_symbols.inspect)
  end
  check('pure i64 counted loop fn f5 emits zero jyt_llvm_add_value calls',
        !user_int_fns[5].nil? && !user_int_fns[5].calls?('jyt_llvm_add_value'), user_int_fns[5]&.called_symbols.inspect)

  # ==========================================================================
  # 3. Dynamic map lookup & Float / String narrowing: warns before narrowing,
  #    passes --deny boxed_fallback + emits native `fadd double` / `fmul double`
  #    after `.to_f`, `Float(x)`, `is_float?(x)`, `.to_s`, `is_string?(x)`!
  # ==========================================================================
  unboxed_map_bad = File.join(tmp, 'rows_dynamic.jyt')
  File.write(unboxed_map_bad, <<~HEY)
    fn sum_prices(rows)
      let total = 0.0
      let i = 0
      while i < len(rows)
        let row = rows[i]
        set total = total + row['price']
        set i = i + 1
      end
      return total
    end

    program
      says sum_prices([{price: 1.5}, {price: 2.5}])
    end
  HEY

  _o, map_warn_err, map_warn_st = run_hey.call('check', '--warn-boxed', unboxed_map_bad, cache_home: cache_home)
  check('dynamic map lookup in loop warns under --warn-boxed', map_warn_st.exitstatus == 0 && map_warn_err.include?('warning[boxed_fallback]:'), map_warn_err)
  check('dynamic map lookup warning names rows[i]["price"] and suggests .to_f', (map_warn_err.include?('rows[i]["price"]') || map_warn_err.include?('row["price"]')) && map_warn_err.include?('.to_f'), map_warn_err)

  float_str_narrowed_src = File.join(tmp, 'float_str_narrowed.jyt')
  File.write(float_str_narrowed_src, <<~HEY)
    fn weighted_total(rows, scale, bonus)
      let factor = Float(scale)
      let extra = 0.0
      if is_float?(bonus)
        set extra = bonus
      end
      let total = 0.0
      let i = 0
      let n = len(rows)
      while i < n
        let row = rows[i]
        let price = to_s(row['price']).to_f
        set total = total + price * factor + extra
        set i = i + 1
      end
      return total
    end

    fn repeat_tag(raw_tag, count)
      let limit = to_i(count)
      let unit = ''
      if is_string?(raw_tag)
        set unit = raw_tag
      else
        set unit = to_s(raw_tag)
      end
      let out = ''
      let i = 0
      while i < limit
        set out = out + unit
        set i = i + 1
      end
      return out
    end

    program
      let rows = [{price: '1.25'}, {price: 2.75}]
      says weighted_total(rows, 2, 0.5)
      says repeat_tag('ab', 3)
      says repeat_tag(7, 3)
    end
  HEY

  flt_app = File.join(tmp, 'float_str_bin')
  _o, flt_bld_err, flt_bld_st = run_hey.call('build', '--deny', 'boxed_fallback', '--keep-ir', float_str_narrowed_src, '-o', flt_app, cache_home: cache_home)
  check('float & string narrowed loops pass hey build --deny boxed_fallback with 0 warnings', flt_bld_st.exitstatus == 0 && flt_bld_err.empty?, flt_bld_err)

  flt_out, flt_run_err, flt_run_st = Open3.capture3(flt_app)
  check('float & string narrowed binary produces exact expected output', flt_run_st.exitstatus == 0 && flt_out == "9.0\nababab\n777\n", "out=#{flt_out.inspect} err=#{flt_run_err}")

  flt_mir_path = File.join(tmp, 'float_str_narrowed.mir')
  # Each phase consumes the previous phase's artifact: admit -> hir -> mir.
  run_hey.call('phase', 'admit', float_str_narrowed_src, '-o', flt_mir_path + '.admitted', cache_home: cache_home)
  run_hey.call('phase', 'hir', flt_mir_path + '.admitted', '-o', flt_mir_path + '.hir', cache_home: cache_home)
  _o, flt_mir_err, flt_mir_st = run_hey.call('phase', 'mir', flt_mir_path + '.hir', '-o', flt_mir_path, cache_home: cache_home)
  check('hey phase mir succeeds on float_str_narrowed.jyt', flt_mir_st.exitstatus == 0 && File.file?(flt_mir_path), flt_mir_err)
  flt_mir_json = JSON.parse(File.read(flt_mir_path), max_nesting: false)
  flt_fn_mir = flt_mir_json.fetch('functions').find { |fn| fn.dig('target', 'unit') == 0 && fn.dig('target', 'id') == 0 }
  flt_opcodes = flt_fn_mir.fetch('blocks').flat_map { |b| b.fetch('operations') }.map { |op| op.dig('attributes', 'physical', 'opcode') }
  check('verified MIR weighted_total selects f64_multiply and f64_add', flt_opcodes.include?('f64_multiply') && flt_opcodes.include?('f64_add'), flt_opcodes.inspect)

  flt_mod = LlvmIntrinsicAbi.probe_module("#{flt_app}.ll")
  flt_fn_ir = flt_mod.fn('hey_fn_u0_f0')
  str_fn_ir = flt_mod.fn('hey_fn_u0_f1')
  check('weighted_total emits native fmul double in LLVM IR', !flt_fn_ir.nil? && flt_fn_ir.inst?('fmul', type: 'double'), flt_fn_ir&.insts.inspect)
  check('weighted_total emits native fadd double in LLVM IR', !flt_fn_ir.nil? && flt_fn_ir.inst?('fadd', type: 'double'), flt_fn_ir&.insts.inspect)
  check('weighted_total emits zero boxed jyt_llvm_add_value or jyt_llvm_mul_value',
        !flt_fn_ir.nil? && !flt_fn_ir.calls?('jyt_llvm_add_value') && !flt_fn_ir.calls?('jyt_llvm_mul_value'), flt_fn_ir&.called_symbols.inspect)
  check('repeat_tag emits unboxed JytStr concat/append in LLVM IR',
        !str_fn_ir.nil? && (str_fn_ir.calls?('jyt_llvm_string_concat') || str_fn_ir.calls?('jyt_llvm_string_append_owned')) && !str_fn_ir.calls?('jyt_llvm_add_value'),
        str_fn_ir&.called_symbols.inspect)

  # ==========================================================================
  # 4. Per-(file, line, kind) deduplication & file-level `warnings` overrides
  # ==========================================================================
  dedup_src = File.join(tmp, 'dedup_line.jyt')
  File.write(dedup_src, <<~HEY)
    fn combine_line(a, b, c)
      let acc = 0
      let i = 0
      while i < 4
        set acc = acc + a + b + c
        set i = i + 1
      end
      return acc
    end

    program
      says combine_line(1, 2, 3)
    end
  HEY

  _o, dedup_err, dedup_st = run_hey.call('check', '--warn-boxed', dedup_src, cache_home: cache_home)
  line5_arith_warnings = dedup_err.lines.select { |l| l.include?('dedup_line.jyt:5:') && l.include?("loop arithmetic '+'") } # NOT-A-CITATION: expected diagnostic text.
  check('chained dynamic arithmetic on one line deduplicates to 1 arithmetic warning', dedup_st.exitstatus == 0 && line5_arith_warnings.length == 1, dedup_err)

  decl_deny_over_allow_src = File.join(tmp, 'decl_deny_over_allow.jyt')
  File.write(decl_deny_over_allow_src, <<~HEY)
    warnings deny: [:boxed_fallback]

    fn sum_dyn(n)
      let acc = 0
      let i = 0
      while i < n
        set acc = acc + i
        set i = i + 1
      end
      return acc
    end

    program
      says sum_dyn(5)
    end
  HEY

  _o, dw_err, dw_st = run_hey.call('check', '--allow', 'boxed_fallback', decl_deny_over_allow_src, cache_home: cache_home)
  check('file-level warnings deny: [:boxed_fallback] overrides CLI --allow', dw_st.exitstatus == 2 && dw_err.include?('error[boxed_fallback]:'), dw_err)

  decl_allow_src = File.join(tmp, 'decl_allow.jyt')
  File.write(decl_allow_src, <<~HEY)
    warnings allow: [:boxed_fallback]

    fn sum_dyn(n)
      let acc = 0
      let i = 0
      while i < n
        set acc = acc + i
        set i = i + 1
      end
      return acc
    end

    program
      says sum_dyn(5)
    end
  HEY

  _o, da_err, da_st = run_hey.call('check', '--deny', 'boxed_fallback', decl_allow_src, cache_home: cache_home)
  check('file-level warnings allow: [:boxed_fallback] overrides CLI --deny', da_st.exitstatus == 0 && !da_err.include?('boxed_fallback'), da_err)

  decl_deny_src = File.join(tmp, 'decl_deny.jyt')
  File.write(decl_deny_src, <<~HEY)
    warnings deny: [:boxed_fallback]

    fn sum_dyn(n)
      let acc = 0
      let i = 0
      while i < n
        set acc = acc + i
        set i = i + 1
      end
      return acc
    end

    program
      says sum_dyn(5)
    end
  HEY

  _o, dd_err, dd_st = run_hey.call('check', decl_deny_src, cache_home: cache_home)
  check('file-level warnings deny: [:boxed_fallback] fails check with exit 2', dd_st.exitstatus == 2 && dd_err.include?('error[boxed_fallback]:'), dd_err)

  # ==========================================================================
  # 5. InlineInt ([000.104]), Map.update/increment & Bytes ([000.105]), and
  #    Array-demotion / Map-3-probe / bitwise --warn-boxed diagnostics ([000.107])
  # ==========================================================================
  data_file = File.join(tmp, 'records.txt')
  File.write(data_file, "alpha;12.5\nbeta;-3.4\nalpha;7.5\n")
  fast_uprog = File.join(tmp, 'inlineint_map_bytes_fast.jyt')
  File.write(fast_uprog, <<~HEY)
    import 'stdlib:Bytes'
    import 'stdlib:Map'
    import 'stdlib:Files'
    import 'stdlib:Result'

    fn add_five(existing)
      return to_i(existing) + 5
    end

    fn sum_unbounded_while(n)
      let lim = to_i(n)
      let acc = 0
      let i = 0
      while i < lim
        set acc = acc + i * 3 + 1
        set i = i + 1
      end
      return acc
    end

    fn fib_rec(n)
      let k = to_i(n)
      if k <= 1
        return k
      end
      return fib_rec(k - 1) + fib_rec(k - 2)
    end

    fn count_buckets(n)
      let lim = to_i(n)
      let counts = [0, 0, 0, 0]
      let i = 0
      while i < lim
        let b = i % 4
        set counts = put(counts, b, counts[b] + 1)
        set i = i + 1
      end
      return counts[0] + counts[1] + counts[2] + counts[3]
    end

    fn on_line(start, stop)
      return stop - start
    end

    program
      says sum_unbounded_while(100)
      says fib_rec(10)
      says count_buckets(20)
      let big = 4611686018427387903
      says big + big + 2

      let m = {}
      set m = Map.increment(m, 'k1', 4)
      set m = Map.increment(m, 'k1', 6)
      set m = Map.update(m, 'k2', 10, add_five)
      set m = Map.update(m, 'k2', 10, add_five)
      says m['k1']
      says m['k2']

      let mapped = Files.map_readonly('#{data_file}')
      let buf = mapped.value
      let wrapped = Result.ok(buf).value
      let semi = Bytes.find_byte(wrapped, 59, 0)
      let nl = Bytes.find_byte(wrapped, 10, 0)
      let key_a = Bytes.slice(wrapped, 0, semi)
      let bm = {}
      set bm = Map.increment(bm, key_a, 100)
      set bm = Map.increment(bm, key_a, 23)
      says bm['alpha']
      says Bytes.slice_equals?(wrapped, 0, Bytes.from_text('alpha', 'utf8'))
      says Bytes.parse_fixed_slice(wrapped, semi + 1, nl - semi - 1, 1)
      says Bytes.parse_int(Bytes.from_text('-42', 'utf8'))
      says Bytes.parse_fixed(Bytes.from_text('-12.5', 'utf8'), 1)
      let parts = Bytes.split_once(Bytes.from_text('foo=123', 'utf8'), 61)
      says Bytes.parse_int_slice(parts.right, 0, len(parts.right))
      Bytes.each_line(wrapped, on_line)
      says len(wrapped)
    end
  HEY

  fast_uprog_bin = File.join(tmp, 'inlineint_map_bytes_fast_bin')
  _o, fu_err, fu_st = run_hey.call('build', '--deny', 'boxed_fallback', '--keep-ir', fast_uprog, '-o', fast_uprog_bin, cache_home: cache_home)
  check('idiomatic InlineInt + Map.update/increment + Bytes + Result<Bytes> program builds with 0 boxed warnings', fu_st.exitstatus == 0 && fu_err.empty?, fu_err)

  fu_out, fu_run_err, fu_run_st = Open3.capture3({ 'JYT_RC_ASSERT' => '1' }, fast_uprog_bin)
  expected_fu = "14950\n55\n20\n9223372036854775808\n10\n15\n123\ntrue\n125\n-42\n-125\n123\n31\n"
  check('InlineInt + Map.update/increment + Bytes + Result<Bytes> binary runs cleanly under JYT_RC_ASSERT=1', fu_run_st.exitstatus == 0 && fu_out == expected_fu, "out=#{fu_out.inspect} err=#{fu_run_err}")

  fu_mod = LlvmIntrinsicAbi.probe_module("#{fast_uprog_bin}.ll")
  check('unbounded while/recursive loops emit 63-bit InlineInt fast helpers (@jyt_llvm_mi_add)',
        fu_mod.calls?('jyt_llvm_mi_add') && fu_mod.calls?('jyt_llvm_i64_to_mi'), 'missing InlineInt helpers')
  check('IntArray loop update emits unboxed array_set_{i64,mi}_take_receiver',
        fu_mod.calls?('jyt_llvm_array_set_i64_take_receiver') || fu_mod.calls?('jyt_llvm_array_set_mi_take_receiver'),
        'missing array_set_{i64,mi}_take_receiver')
  has_map_helper = ->(base) { fu_mod.calls?(base) || fu_mod.calls?("#{base}_take_receiver") }
  check('Map.increment and Map.update lower to single-probe runtime helpers',
        has_map_helper.call('jyt_llvm_map_increment_str_i64') &&
          has_map_helper.call('jyt_llvm_map_increment_i64_value') &&
          has_map_helper.call('jyt_llvm_map_update_str_value'),
        'missing single-probe map helpers')
  check('Bytes slice helpers lower directly to zero-copy native symbols',
        fu_mod.calls?('jyt_llvm_bytes_slice_equals_i64') && fu_mod.calls?('jyt_llvm_bytes_parse_fixed_slice_i64') && fu_mod.calls?('jyt_llvm_bytes_parse_int_slice_i64') && fu_mod.calls?('jyt_llvm_bytes_each_line_value'),
        'missing Bytes native symbols')

  warn_extra_src = File.join(tmp, 'warn_demote_map_bit.jyt')
  File.write(warn_extra_src, <<~HEY)
    fn demote_arr(n)
      let xs = [1, 2, 3]
      set xs = push(xs, 'oops')
      return len(xs)
    end

    fn map_three_probe(keys)
      let m = {}
      let i = 0
      while i < len(keys)
        let k = keys[i]
        if has?(m, k)
          set m = put(m, k, m[k] + 1)
        else
          set m = put(m, k, 1)
        end
        set i = i + 1
      end
      return m
    end

    fn bitwise_dyn(x, y)
      let acc = 0
      let i = 0
      while i < 4
        set acc = acc + (x & y)
        set i = i + 1
      end
      return acc
    end

    fn indirect_in_loop(cb)
      let acc = 0
      let i = 0
      while i < 3
        set acc = acc + to_i(cb(i))
        set i = i + 1
      end
      return acc
    end

    fn inc_one(v)
      return v + 1
    end

    program
      says demote_arr(3)
      says len(map_three_probe(['a', 'b', 'a']))
      says bitwise_dyn(7, 3)
      says indirect_in_loop(inc_one)
    end
  HEY

  _o, we_err, we_st = run_hey.call('check', '--warn-boxed', warn_extra_src, cache_home: cache_home)
  check('array demotion to boxed emits exact file:line:col warning', we_st.exitstatus == 0 && we_err.include?('warn_demote_map_bit.jyt:3:12: warning[boxed_fallback]:') && we_err.include?('IntArray'), we_err) # NOT-A-CITATION: expected diagnostic text.
  check('3-probe has?+get+put map loop emits exact file:line:col warning suggesting Map.increment/Map.update', we_err.include?('warn_demote_map_bit.jyt:13:15: warning[boxed_fallback]:') && we_err.include?('Map.increment') && we_err.include?('Map.update'), we_err) # NOT-A-CITATION: expected diagnostic text.
  check('dynamic bitwise op in loop emits exact file:line:col warning suggesting .to_i', we_err.include?('warn_demote_map_bit.jyt:26:22: warning[boxed_fallback]:') && we_err.include?("bitwise operation '&'") && we_err.include?('.to_i'), we_err) # NOT-A-CITATION: expected diagnostic text.
  check('indirect call in loop emits boxed_fallback warning naming cb', we_err.include?("loop indirect call through 'cb' boxes arguments and result as JytValue"), we_err)

  # ==========================================================================
  # 6. Zero TypeScript-style `: Type` syntax anywhere in diagnostic messages!
  # ==========================================================================
  combined_diags = all_diagnostic_outputs.join("\n")
  check('non-empty diagnostic corpus collected for TS-syntax check', !combined_diags.empty?)
  check(
    'zero TypeScript-style `: Type` annotations appear anywhere in diagnostic output',
    !combined_diags.match?(FORBIDDEN_TS_ANNOTATION),
    combined_diags
  )
end

phys_src = File.read(File.join(ROOT, 'stdlib', 'JytMirPhysical.jyt'))
warn_src = File.read(File.join(ROOT, 'stdlib', 'JytMirWarnings.jyt'))
diag_src = File.read(File.join(ROOT, 'stdlib', 'JytDiagnostics.jyt'))
tip_literals = (phys_src.scan(/'[^']*tip:[^']*'|\"[^\"]*tip:[^\"]*\"/) + warn_src.scan(/'[^']*tip:[^']*'|\"[^\"]*tip:[^\"]*\"/) + diag_src.scan(/'[^']*boxed_fallback[^']*'/))
check(
  'compiler diagnostic source templates contain zero TypeScript `: Type` syntax suggestions',
  tip_literals.none? { |lit| lit.match?(FORBIDDEN_TS_ANNOTATION) },
  tip_literals.inspect
)

if failures.any?
  warn "warn_boxed_and_narrowing_test: #{failures.length} failure(s) out of #{pass_count + failures.length} checks"
  exit 1
end

puts "warn_boxed_and_narrowing_test: PASS (#{pass_count} checks)"
