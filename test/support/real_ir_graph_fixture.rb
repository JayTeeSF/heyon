# Native semantic SSA graph fixture builder shared by compiler pass tests.
require 'digest'
require 'fileutils'
require 'open3'
require_relative 'native_hey_driver'

# JytIr's MIR opcode numbers, read from stdlib/JytIr.jyt's structured JytIr.all_ops() list via a compiled Hey driver,
# so the tests never keep a second copy of the numbers or branch on cold formatting strings. The printed table is
# cached under build/ by the digest of everything that determines it (JytIr.jyt, Result.jyt, the driver, hey-compile,
# and the pipeline product).
module JytIrOpcodes
  ROOT = File.expand_path('../..', __dir__)
  DRIVER = File.join(ROOT, 'test', 'fixtures', 'compiler', 'real_ir_correction', 'opcode_table_driver.jyt')
  INPUTS = [File.join(ROOT, 'stdlib', 'JytIr.jyt'), File.join(ROOT, 'stdlib', 'Result.jyt'), DRIVER].freeze
  CACHE = File.join(ROOT, 'build', 'test-support', 'hey-ir-opcodes')

  # Compiles the driver into WORK and returns JytIr's structured opcode descriptors, without the cache.
  def self.read_descriptors_from_heyir(work, pipeline: NativeHeyDriver.pipeline)
    exe = NativeHeyDriver.compile(DRIVER, File.join(work, 'opcode_table_driver'), work: work, pipeline: pipeline)
    stdout, stderr, status = Open3.capture3(NativeHeyDriver.clean_env(work, pipeline), exe, chdir: ROOT)
    raise "opcode_table_driver failed (exit #{status.exitstatus}): #{stdout}#{stderr}" unless status.success?
    parse_descriptors(stdout)
  end

  # Compiles the driver into WORK and returns JytIr's table as {name => id}, without the cache.
  def self.read_from_heyir(work, pipeline: NativeHeyDriver.pipeline)
    descriptors_to_table(read_descriptors_from_heyir(work, pipeline: pipeline))
  end

  def self.parse_descriptors(text)
    seen_names = {}
    seen_ids = {}
    descriptors = text.each_line(chomp: true).map do |line|
      m = line.match(/\A(\d+) ([a-z0-9_]+) (operation|terminator)\z/) or
        raise "opcode_table_driver printed an unexpected line: #{line.inspect}"
      id = Integer(m[1])
      name = m[2]
      terminator = (m[3] == 'terminator')
      raise "JytIr names opcode #{name} twice" if seen_names.key?(name)
      raise "JytIr assigns opcode id #{id} twice (#{seen_ids[id]} and #{name})" if seen_ids.key?(id)
      seen_names[name] = true
      seen_ids[id] = name
      { id: id, name: name, terminator: terminator }.freeze
    end
    raise 'opcode_table_driver printed no opcodes' if descriptors.empty?
    expected_ids = (1..descriptors.size).to_a
    actual_ids = descriptors.map { |d| d[:id] }.sort
    raise "JytIr opcode ids must be dense 1..#{descriptors.size}, got #{actual_ids.inspect}" unless actual_ids == expected_ids
    descriptors.freeze
  end

  def self.descriptors_to_table(descriptors)
    descriptors.to_h { |d| [d[:name], d[:id]] }
  end

  def self.parse(text)
    descriptors_to_table(parse_descriptors(text))
  end

  # Raises unless TABLE ({name => id}) is exactly JytIr's table HEYIR.
  def self.check_agreement!(table, heyir)
    diffs = (table.keys | heyir.keys).sort.filter_map do |name|
      "#{name}: test table #{table[name].inspect}, JytIr #{heyir[name].inspect}" unless table[name] == heyir[name]
    end
    raise "test opcode table disagrees with stdlib/JytIr.jyt: #{diffs.join('; ')}" unless diffs.empty?
    table
  end

  def self.load_descriptors
    pipeline = NativeHeyDriver.pipeline
    key = Digest::SHA256.new
    (INPUTS + [NativeHeyDriver.compiler, pipeline]).each { |path| key << path << "\0" << Digest::SHA256.file(path).hexdigest << "\0" }
    cached = File.join(CACHE, "#{key.hexdigest}.txt")
    return parse_descriptors(File.read(cached)) if File.file?(cached)
    FileUtils.mkdir_p(CACHE)
    work = File.join(CACHE, "work-#{Process.pid}")
    FileUtils.rm_rf(work)
    descriptors = read_descriptors_from_heyir(work, pipeline: pipeline)
    serialized = descriptors.map { |d| "#{d[:id]} #{d[:name]} #{d[:terminator] ? 'terminator' : 'operation'}\n" }.join
    File.write("#{cached}.#{Process.pid}", serialized)
    File.rename("#{cached}.#{Process.pid}", cached)
    FileUtils.rm_rf(work)
    descriptors
  end

  def self.load
    descriptors_to_table(load_descriptors)
  end
end

MIR_OP_DESCRIPTORS = JytIrOpcodes.load_descriptors
MIR_OP = JytIrOpcodes.descriptors_to_table(MIR_OP_DESCRIPTORS).freeze
MIR_OP_NAME = MIR_OP.invert.freeze

def mir_op_id(op_or_name)
  op_or_name.is_a?(Integer) ? op_or_name : MIR_OP.fetch(op_or_name.to_s)
end

module MirIds
  NK = {
    'node_ref' => 1, 'span' => 2, 'scope_ref' => 3, 'binding_ref' => 4,
    'user_target_ref' => 5, 'worker_target_ref' => 7, 'actor_target_ref' => 8,
    'hir_ref' => 9, 'constant_ref' => 10, 'selector_ref' => 11, 'source_identity' => 12,
    'resolution_scope' => 13, 'resolution_binding' => 14, 'hir_target' => 15,
    'resolution_signature' => 16, 'resolution_reference' => 17, 'actor_construction' => 18,
    'actor_reference' => 19, 'worker_reference' => 20, 'hir_binding' => 21,
    'hir_signature' => 22, 'constant_definition' => 24, 'hir_selector' => 25,
    'const_nil' => 26, 'const_bool' => 27, 'const_int' => 28, 'const_float' => 29,
    'const_utf8' => 30, 'const_bytes' => 31, 'hir_const' => 32, 'hir_binding_read' => 33,
    'hir_unary' => 34, 'hir_binary' => 35, 'hir_direct_call' => 36, 'hir_indirect_call' => 37,
    'hir_function_ref' => 38, 'hir_worker_ref' => 39, 'hir_actor_def_ref' => 40,
    'hir_spawn' => 41, 'hir_supervise' => 42, 'hir_worker_constructor' => 43,
    'hir_array' => 44, 'hir_record' => 45, 'hir_spread' => 46, 'hir_index' => 47,
    'hir_property_read' => 48, 'hir_stringify' => 49, 'hir_parameter_default' => 50,
    'hir_bind' => 51, 'hir_rebind' => 52, 'hir_if' => 53, 'hir_while' => 54,
    'hir_for' => 55, 'hir_return' => 56, 'hir_fail' => 57, 'hir_observe' => 58,
    'hir_write' => 59, 'hir_expr_effect' => 60, 'hir_send' => 61, 'hir_stop' => 62,
    'hir_join' => 63, 'hir_sleep' => 64, 'hir_await' => 65, 'hir_log' => 66,
    'hir_actor_exit' => 67, 'hir_function' => 68, 'hir_worker' => 69, 'hir_actor' => 70,
    'hir_program' => 71, 'hir_unit_init' => 72, 'hir_module' => 73,
    'direct_call' => 74, 'runtime_call' => 75, 'resolution_selector' => 76,
    'entry_target_ref' => 77
  }.freeze

  TY = {
    'Unknown' => 0, 'Void' => 1, 'Nil' => 2, 'Bool' => 3, 'Int' => 4, 'Float' => 5,
    'String' => 6, 'Bytes' => 7, 'Array' => 8, 'IntArray' => 9, 'FloatArray' => 10,
    'BoolArray' => 11, 'Object' => 12, 'Range' => 13, 'Callable' => 15, 'Actor' => 16,
    'ActorDefinition' => 17, 'Worker' => 18, 'Value' => 20,
    'RegionToken' => 21, 'Region' => 21
  }.freeze

  BINOP = {
    'negate' => 1,
    'logical_not' => 2, '!' => 2, 'not' => 2,
    'logical_and' => 6, 'and' => 6, '&&' => 6,
    'logical_or' => 7, 'or' => 7, '||' => 7,
    'add' => 8, '+' => 8,
    'subtract' => 9, '-' => 9,
    'multiply' => 10, '*' => 10,
    'divide' => 11, '/' => 11,
    'modulo' => 12, '%' => 12,
    'power' => 13, '**' => 13,
    'equal' => 14, '==' => 14,
    'not_equal' => 15, '!=' => 15,
    'less' => 16, '<' => 16,
    'less_equal' => 17, '<=' => 17,
    'greater' => 18, '>' => 18,
    'greater_equal' => 19, '>=' => 19,
    'bit_and' => 20, '&' => 20,
    'bit_or' => 21, '|' => 21,
    'bit_xor' => 22, '^' => 22,
    'shift_left' => 23, '<<' => 23,
    'shift_right' => 24, '>>' => 24,
    'range_closed' => 25, '..' => 25,
    'range_half_open' => 26, '..<' => 26
  }.freeze

  OBS = { 'says' => 1, 'print' => 2, 'warn' => 3, 'write' => 4 }.freeze

  REP = {
    'void' => 0, 'i64' => 1, 'f64' => 2, 'bool' => 3, 'nil' => 4, 'string16' => 5,
    'managed_int' => 6, 'bytes' => 7, 'array' => 8, 'object' => 9, 'range' => 10,
    'range_i64' => 11, 'callable' => 12, 'actor' => 13, 'dynamic' => 14, 'region_token' => 15
  }.freeze

  OWN = {
    'none' => 1, 'borrow' => 2, 'consume' => 3, 'owned' => 4, 'borrowed' => 5,
    'alias' => 6, 'borrow_view' => 7, 'borrow_owner' => 8, 'end_borrow_view' => 9,
    'transfer' => 10, 'consume_region' => 11, 'borrowed_view' => 12, 'borrowed_param' => 13,
    'borrowed_owner_phi' => 14, 'region_token' => 15
  }.freeze

  UNIT = { 'function' => 1, 'worker' => 2, 'actor' => 3 }.freeze
  LINK = { 'external' => 1, 'linkonce_odr' => 2, 'internal' => 3, 'private' => 4 }.freeze
  PROOF = {
    'canonical_int_range' => 1,
    'int_op_range' => 2,
    'int_modulo_safe' => 3,
    'counted_range_i64' => 4,
    'perceus_unique_dead_zero_loans' => 5,
    'perceus_reuse' => 5
  }.freeze

  POP_NAMES = %w[
    branch conditional_branch return fail_borrowed fail_float_not_finite fail_float_zero_divisor
    i64_constant f64_constant bool_constant nil_constant string16_empty_constant
    string16_inline_constant string16_static_constant bytes_hex_constant mi_decimal_constant
    identity move bool_copy i64_to_f64 checked_nil_unit range_extract_counted_i64
    bytes_as_dynamic array_as_dynamic object_as_dynamic range_as_dynamic callable_as_dynamic actor_as_dynamic
    dynamic_as_bytes dynamic_as_array dynamic_as_object dynamic_as_range
    checked_bytes_value checked_array_value checked_object_value checked_range_value
    bool_not i64_add i64_subtract i64_multiply i64_modulo i64_negate
    i64_bit_and i64_bit_or i64_bit_xor i64_shift_left i64_shift_right
    i64_equal i64_not_equal i64_less i64_less_equal i64_greater i64_greater_equal
    f64_add f64_subtract f64_multiply f64_divide f64_negate
    f64_equal f64_not_equal f64_less f64_less_equal f64_greater f64_greater_equal
    range_closed_i64 range_half_open_i64 range_length_i64 range_index_i64
    call call_indirect call_indirect_packed extern_call function_ref actor_def_ref
    actor_spawn actor_supervise workers_create jobs_define worker_name_check worker_int_option
    global_load global_store actor_slot_load actor_slot_take actor_slot_store
    actor_is_stop actor_is_init actor_send actor_stop actor_join actor_await actor_set_mailbox
    sleep log
    borrow_field borrow_index_arr borrow_index_str borrow_json_str borrow_slice end_borrow
    to_owned_str to_owned_clone retain_str retain_box drop_str drop_box
    region_enter region_exit obj_open_take
    box_i64 box_bool box_f64 box_nil str_box str_unbox checked_str range_until_box
    checked_callable checked_actor checked_bool checked_f64 checked_nil_box
    f64_pow range_until_i64 range_closed_val range_half_open_val truthy_val iter_advance
    i64_to_str mi_to_str val_to_str val_type_str val_to_i64 str_len parse_fixed_str str_slice format_fixed_str
    bytes_get_i64 arr_get_i64 bytes_get_mi arr_get_mi_idx arr_get_mi arr_get_mi_mi arr_get_f64
    index_int_val json_get_idx index_str_val json_get_str index_val json_get_val json_del_val dot_prop_val
    arr_len json_len slice_i64 slice_val
    arr_seed obj_seed spread_owned_take arr_open_take
    arr_push_i64 json_push_i64 arr_push_i64_owned arr_push_i64_take json_push_i64_owned
    arr_push_f64 arr_push_f64_owned arr_push_f64_take
    arr_push_mi arr_push_mi_owned arr_push_mi_take
    json_push_val json_push_val_owned json_push_val_take
    json_put_key_i64_owned json_put_key_val_owned
    arr_set_i64 arr_set_i64_take arr_set_mi arr_set_mi_take arr_set_mi_mi arr_set_mi_mi_take arr_set_f64 arr_set_f64_take
    json_put_str_i64 json_put_str_i64_take map_inc_str_i64 map_inc_str_i64_take
    json_put_str_mi json_put_str_mi_take map_inc_str_mi map_inc_str_mi_take
    json_put_str_val json_put_str_val_take map_inc_i64 map_inc_i64_take
    json_put_val json_put_val_take map_inc_val map_inc_val_take
    map_update_str map_update_str_take map_update_val map_update_val_take
    json_keys_val json_has_str json_has_val iter_begin iter_current
    split_str split_val_str stream_read_line_i64 parse_fixed_val to_i_base_i64 to_i_base_val
    actor_spawn_named actor_supervise_named actor_by_pid_i64
    obs_says_bool obs_says_f64 obs_print_f64 obs_says_val obs_print_val obs_warn_val
    obs_write_1 obs_write_2 obs_write_3
    str_concat str_append_owned str_equal str_not_equal str_less str_less_equal str_greater str_greater_equal
    i64_add_mi i64_sub_mi i64_mul_mi i64_div_mi i64_shl_mi i64_neg_mi
    mi_add mi_sub mi_mul mi_div mi_mod mi_neg
    mi_equal mi_not_equal mi_less mi_less_equal mi_greater mi_greater_equal
    int_pow_value i64_to_mi mi_to_i64 mi_to_f64 mi_to_dynamic checked_int_i64 range_bound_i64 checked_mi_value
    boxed_add_take_left boxed_divide boxed_add boxed_subtract boxed_multiply boxed_modulo boxed_power
    boxed_bit_and boxed_bit_or boxed_bit_xor boxed_shift_left boxed_shift_right value_negate
    numeric_equal numeric_not_equal numeric_less numeric_less_equal numeric_greater numeric_greater_equal
    value_equal value_not_equal value_less value_less_equal value_greater value_greater_equal
    dot_prop_i64 record_seed json_put_key_val_owned_take
  ].freeze
  POP = POP_NAMES.each_with_index.to_h { |name, idx| [name, idx + 1] }.freeze

  POP_RUNTIME_BY_NAME = {
    'fail_borrowed' => 'jyt_llvm_fail_borrowed_value',
    'fail_float_not_finite' => 'jyt_llvm_fail_float_not_finite',
    'fail_float_zero_divisor' => 'jyt_llvm_fail_float_zero_divisor',
    'bytes_hex_constant' => 'jyt_llvm_bytes_from_hex_static',
    'mi_decimal_constant' => 'jyt_llvm_int_literal_range_value',
    'actor_send' => 'jyt_llvm_actor_send_value_ptr',
    'actor_stop' => 'jyt_llvm_actor_stop_value_ptr',
    'actor_join' => 'jyt_llvm_actor_join_value_ptr',
    'actor_await' => 'jyt_llvm_actor_await',
    'actor_set_mailbox' => 'jyt_llvm_actor_set_mailbox_ceiling',
    'sleep' => 'jyt_llvm_sleep_value',
    'log' => 'jyt_llvm_log_value',
    'borrow_index_arr' => 'jyt_llvm_index_read_index_borrowed_value',
    'borrow_index_str' => 'jyt_llvm_index_read_str_borrowed_value',
    'borrow_json_str' => 'jyt_llvm_json_get_str_borrowed_value',
    'borrow_slice' => 'jyt_str_slice',
    'to_owned_str' => 'jyt_str_to_owned',
    'to_owned_clone' => 'jyt_llvm_value_clone_ptr',
    'obj_open_take' => 'jyt_llvm_json_reuse_open_take',
    'box_i64' => 'jyt_llvm_int_value',
    'box_bool' => 'jyt_llvm_bool_value',
    'box_f64' => 'jyt_llvm_float_value',
    'box_nil' => 'jyt_llvm_nil_value',
    'str_box' => 'jyt_llvm_string_box',
    'str_unbox' => 'jyt_llvm_string_unbox',
    'checked_str' => 'jyt_llvm_checked_string_value',
    'range_until_box' => 'jyt_llvm_range_until_value',
    'checked_callable' => 'jyt_llvm_checked_callable_value',
    'checked_actor' => 'jyt_llvm_checked_actor_value',
    'checked_bool' => 'jyt_llvm_checked_bool_i64',
    'checked_f64' => 'jyt_llvm_checked_float_f64',
    'checked_nil_box' => 'jyt_llvm_checked_nil_value',
    'f64_pow' => 'jyt_llvm_float_pow_f64',
    'range_until_i64' => 'jyt_llvm_range_until_value',
    'range_closed_val' => 'jyt_llvm_range_closed_value',
    'range_half_open_val' => 'jyt_llvm_range_half_open_value',
    'truthy_val' => 'jyt_llvm_truthy_i64',
    'iter_advance' => 'jyt_llvm_for_advance_i64',
    'i64_to_str' => 'jyt_llvm_i64_to_str',
    'mi_to_str' => 'jyt_llvm_mi_to_str',
    'val_to_str' => 'jyt_llvm_to_s_value_string',
    'val_type_str' => 'jyt_llvm_type_value_string',
    'val_to_i64' => 'jyt_llvm_value_to_i64',
    'str_len' => 'jyt_str_length',
    'parse_fixed_str' => 'jyt_llvm_parse_fixed_str_i64',
    'str_slice' => 'jyt_str_slice',
    'format_fixed_str' => 'jyt_llvm_format_fixed_str',
    'bytes_get_i64' => 'jyt_llvm_byte_at_value_i64',
    'arr_get_i64' => 'jyt_llvm_array_get_i64',
    'bytes_get_mi' => 'jyt_llvm_byte_at_mi_i64',
    'arr_get_mi_idx' => 'jyt_llvm_array_get_mi_idx_i64',
    'arr_get_mi' => 'jyt_llvm_array_get_mi',
    'arr_get_mi_mi' => 'jyt_llvm_array_get_mi_mi',
    'arr_get_f64' => 'jyt_llvm_array_get_f64',
    'index_int_val' => 'jyt_llvm_index_read_int_value',
    'json_get_idx' => 'jyt_llvm_json_get_index_value',
    'index_str_val' => 'jyt_llvm_index_read_str_value',
    'json_get_str' => 'jyt_llvm_json_get_str_value',
    'index_val' => 'jyt_llvm_index_read_value',
    'json_get_val' => 'jyt_llvm_json_get_value',
    'json_del_val' => 'jyt_llvm_json_delete_value',
    'dot_prop_val' => 'jyt_llvm_json_dot_property_value',
    'arr_len' => 'jyt_llvm_container_length_i64',
    'json_len' => 'jyt_llvm_json_len_i64',
    'slice_i64' => 'jyt_llvm_slice_value',
    'slice_val' => 'jyt_llvm_slice_boxed_value',
    'arr_seed' => 'jyt_llvm_json_array_literal_seed_value',
    'obj_seed' => 'jyt_llvm_json_object_literal_seed_value',
    'spread_owned_take' => 'jyt_llvm_json_spread_value_owned_take',
    'arr_open_take' => 'jyt_llvm_json_array_reuse_open_take',
    'arr_push_i64' => 'jyt_llvm_array_push_i64',
    'json_push_i64' => 'jyt_llvm_json_push_i64',
    'arr_push_i64_owned' => 'jyt_llvm_array_push_i64_owned',
    'arr_push_i64_take' => 'jyt_llvm_array_push_i64_take_receiver',
    'json_push_i64_owned' => 'jyt_llvm_json_push_i64_owned',
    'arr_push_f64' => 'jyt_llvm_array_push_f64',
    'arr_push_f64_owned' => 'jyt_llvm_array_push_f64_owned',
    'arr_push_f64_take' => 'jyt_llvm_array_push_f64_take_receiver',
    'arr_push_mi' => 'jyt_llvm_array_push_mi',
    'arr_push_mi_owned' => 'jyt_llvm_array_push_mi_owned',
    'arr_push_mi_take' => 'jyt_llvm_array_push_mi_take_receiver',
    'json_push_val' => 'jyt_llvm_json_push_value',
    'json_push_val_owned' => 'jyt_llvm_json_push_value_owned',
    'json_push_val_take' => 'jyt_llvm_json_push_value_take_receiver',
    'json_put_key_i64_owned' => 'jyt_llvm_json_put_key_i64_owned',
    'json_put_key_val_owned' => 'jyt_llvm_json_put_key_value_owned',
    'arr_set_i64' => 'jyt_llvm_array_set_i64',
    'arr_set_i64_take' => 'jyt_llvm_array_set_i64_take_receiver',
    'arr_set_mi' => 'jyt_llvm_array_set_mi',
    'arr_set_mi_take' => 'jyt_llvm_array_set_mi_take_receiver',
    'arr_set_mi_mi' => 'jyt_llvm_array_set_mi_mi',
    'arr_set_mi_mi_take' => 'jyt_llvm_array_set_mi_mi_take_receiver',
    'arr_set_f64' => 'jyt_llvm_array_set_f64',
    'arr_set_f64_take' => 'jyt_llvm_array_set_f64_take_receiver',
    'json_put_str_i64' => 'jyt_llvm_json_put_str_i64',
    'json_put_str_i64_take' => 'jyt_llvm_json_put_str_i64_take_receiver',
    'map_inc_str_i64' => 'jyt_llvm_map_increment_str_i64',
    'map_inc_str_i64_take' => 'jyt_llvm_map_increment_str_i64_take_receiver',
    'json_put_str_mi' => 'jyt_llvm_json_put_str_mi',
    'json_put_str_mi_take' => 'jyt_llvm_json_put_str_mi_take_receiver',
    'map_inc_str_mi' => 'jyt_llvm_map_increment_str_mi',
    'map_inc_str_mi_take' => 'jyt_llvm_map_increment_str_mi_take_receiver',
    'json_put_str_val' => 'jyt_llvm_json_put_str_value',
    'json_put_str_val_take' => 'jyt_llvm_json_put_str_value_take_receiver',
    'map_inc_i64' => 'jyt_llvm_map_increment_i64_value',
    'map_inc_i64_take' => 'jyt_llvm_map_increment_i64_value_take_receiver',
    'json_put_val' => 'jyt_llvm_json_put_value',
    'json_put_val_take' => 'jyt_llvm_json_put_value_take_receiver',
    'map_inc_val' => 'jyt_llvm_map_increment_value',
    'map_inc_val_take' => 'jyt_llvm_map_increment_value_take_receiver',
    'map_update_str' => 'jyt_llvm_map_update_str_value',
    'map_update_str_take' => 'jyt_llvm_map_update_str_value_take_receiver',
    'map_update_val' => 'jyt_llvm_map_update_value',
    'map_update_val_take' => 'jyt_llvm_map_update_value_take_receiver',
    'json_keys_val' => 'jyt_llvm_json_keys_value',
    'json_has_str' => 'jyt_llvm_json_has_str_i64',
    'json_has_val' => 'jyt_llvm_json_has_value_i64',
    'iter_begin' => 'jyt_llvm_for_begin_value',
    'iter_current' => 'jyt_llvm_for_current_value',
    'split_str' => 'jyt_llvm_split_str_value',
    'split_val_str' => 'jyt_llvm_split_value_str_value',
    'stream_read_line_i64' => 'jyt_llvm_stream_read_line_i64_value',
    'parse_fixed_val' => 'jyt_llvm_parse_fixed_value_i64',
    'to_i_base_i64' => 'jyt_llvm_value_to_i_base64',
    'to_i_base_val' => 'jyt_llvm_value_to_i_boxed_base64',
    'actor_spawn_named' => 'jyt_llvm_actor_spawn_named',
    'actor_supervise_named' => 'jyt_llvm_actor_supervise_named',
    'actor_by_pid_i64' => 'jyt_llvm_actor_by_pid_value_i64',
    'obs_says_bool' => 'jyt_llvm_says_bool',
    'obs_says_f64' => 'jyt_llvm_says_f64',
    'obs_print_f64' => 'jyt_llvm_print_f64',
    'obs_says_val' => 'jyt_llvm_says_value',
    'obs_print_val' => 'jyt_llvm_print_value',
    'obs_warn_val' => 'jyt_llvm_warn_value',
    'obs_write_1' => 'jyt_llvm_write_value',
    'obs_write_2' => 'jyt_llvm_write_target_value',
    'obs_write_3' => 'jyt_llvm_write_mode_value',
    'str_concat' => 'jyt_llvm_string_concat',
    'str_append_owned' => 'jyt_llvm_string_append_owned',
    'str_equal' => 'jyt_llvm_string_equal',
    'str_not_equal' => 'jyt_llvm_string_not_equal',
    'str_less' => 'jyt_llvm_string_less',
    'str_less_equal' => 'jyt_llvm_string_less_equal',
    'str_greater' => 'jyt_llvm_string_greater',
    'str_greater_equal' => 'jyt_llvm_string_greater_equal',
    'i64_add_mi' => 'jyt_llvm_i64_add_mi',
    'i64_sub_mi' => 'jyt_llvm_i64_sub_mi',
    'i64_mul_mi' => 'jyt_llvm_i64_mul_mi',
    'i64_div_mi' => 'jyt_llvm_i64_div_mi',
    'i64_shl_mi' => 'jyt_llvm_i64_shl_mi',
    'i64_neg_mi' => 'jyt_llvm_i64_neg_mi',
    'mi_add' => 'jyt_llvm_mi_add',
    'mi_sub' => 'jyt_llvm_mi_sub',
    'mi_mul' => 'jyt_llvm_mi_mul',
    'mi_div' => 'jyt_llvm_mi_div',
    'mi_mod' => 'jyt_llvm_mi_mod',
    'mi_neg' => 'jyt_llvm_mi_neg',
    'mi_equal' => 'jyt_llvm_mi_equal',
    'mi_not_equal' => 'jyt_llvm_mi_not_equal',
    'mi_less' => 'jyt_llvm_mi_less',
    'mi_less_equal' => 'jyt_llvm_mi_less_equal',
    'mi_greater' => 'jyt_llvm_mi_greater',
    'mi_greater_equal' => 'jyt_llvm_mi_greater_equal',
    'int_pow_value' => 'jyt_llvm_int_pow_value',
    'i64_to_mi' => 'jyt_llvm_i64_to_mi',
    'mi_to_i64' => 'jyt_llvm_mi_to_i64',
    'mi_to_f64' => 'jyt_llvm_mi_to_f64',
    'mi_to_dynamic' => 'jyt_llvm_mi_to_dynamic',
    'checked_int_i64' => 'jyt_llvm_checked_int_i64',
    'range_bound_i64' => 'jyt_llvm_range_bound_i64',
    'checked_mi_value' => 'jyt_llvm_checked_mi_value',
    'boxed_add_take_left' => 'jyt_llvm_add_value_take_left',
    'boxed_divide' => 'jyt_llvm_div_value',
    'boxed_add' => 'jyt_llvm_add_value',
    'boxed_subtract' => 'jyt_llvm_sub_value',
    'boxed_multiply' => 'jyt_llvm_mul_value',
    'boxed_modulo' => 'jyt_llvm_mod_value',
    'boxed_power' => 'jyt_llvm_pow_value',
    'boxed_bit_and' => 'jyt_llvm_bitwise_and_value',
    'boxed_bit_or' => 'jyt_llvm_bitwise_or_value',
    'boxed_bit_xor' => 'jyt_llvm_bitwise_xor_value',
    'boxed_shift_left' => 'jyt_llvm_shift_left_value',
    'boxed_shift_right' => 'jyt_llvm_shift_right_value',
    'value_negate' => 'jyt_llvm_neg_value',
    'numeric_equal' => 'jyt_llvm_numeric_equal',
    'numeric_not_equal' => 'jyt_llvm_numeric_not_equal',
    'numeric_less' => 'jyt_llvm_numeric_less',
    'numeric_less_equal' => 'jyt_llvm_numeric_less_equal',
    'numeric_greater' => 'jyt_llvm_numeric_greater',
    'numeric_greater_equal' => 'jyt_llvm_numeric_greater_equal',
    'value_equal' => 'jyt_llvm_value_equal_i64',
    'value_not_equal' => 'jyt_llvm_value_not_equal_i64',
    'value_less' => 'jyt_llvm_value_less_i64',
    'value_less_equal' => 'jyt_llvm_value_less_equal_i64',
    'value_greater' => 'jyt_llvm_value_greater_i64',
    'value_greater_equal' => 'jyt_llvm_value_greater_equal_i64',
    'dot_prop_i64' => 'jyt_llvm_dot_property_i64',
    'record_seed' => 'jyt_llvm_json_record_seed_value',
    'json_put_key_val_owned_take' => 'jyt_llvm_json_put_key_value_owned_take'
  }.freeze
  POP_RUNTIME = POP_RUNTIME_BY_NAME.to_h { |name, sym| [POP.fetch(name), sym] }.freeze
end

def mir_kind_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::NK.fetch(v.to_s)
end

def mir_type_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::TY.fetch(v.to_s, -1)
end

def mir_binop_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::BINOP.fetch(v.to_s, -1)
end

def mir_obs_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::OBS.fetch(v.to_s, -1)
end

def mir_rep_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::REP.fetch(v.to_s, -1)
end

def mir_own_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::OWN.fetch(v.to_s, -1)
end

def mir_unit_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::UNIT.fetch(v.to_s, -1)
end

def mir_link_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::LINK.fetch(v.to_s, -1)
end

def mir_proof_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::PROOF.fetch(v.to_s, -1)
end

def mir_pop_id(v)
  return nil if v.nil?
  v.is_a?(Integer) ? v : MirIds::POP.fetch(v.to_s, -1)
end

def mir_managed_rep?(rep)
  id = mir_rep_id(rep)
  id == 5 || (id >= 6 && id <= 10) || (id >= 12 && id <= 14)
end

def mir_box_rep?(rep)
  id = mir_rep_id(rep)
  (id >= 6 && id <= 10) || (id >= 12 && id <= 14)
end

def mir_effective_runtime(contract)
  return nil unless contract.is_a?(Hash)
  rt = contract['runtime'] || contract[:runtime]
  return rt unless rt.nil?
  pid = contract['pop_id'] || contract[:pop_id]
  MirIds::POP_RUNTIME[pid]
end

class Graph
  attr_reader :fn, :scopes
  def self.kind_id(v); mir_kind_id(v); end
  def self.mir_type_id(v); Object.instance_method(:mir_type_id).bind_call(self, v); end
  def self.mir_binop_id(v); Object.instance_method(:mir_binop_id).bind_call(self, v); end
  def self.mir_rep_id(v); Object.instance_method(:mir_rep_id).bind_call(self, v); end
  def self.mir_own_id(v); Object.instance_method(:mir_own_id).bind_call(self, v); end
  def kind_id(v); mir_kind_id(v); end

  def self.module_scopes(graphs)
    root={kind_id:mir_kind_id('resolution_scope'),id:{kind_id:mir_kind_id('scope_ref'),unit_id:0,scope_id:0},origin:{kind_id:mir_kind_id('node_ref'),unit_id:0,node_id:0},parent:nil,kind:1,span:nil}
    [root]+graphs.flat_map(&:scopes)
  end
  def initialize(id=0,result='Int')
    @scopes=[]
    @next_scope_id=id*100+1
    fn_scope=new_scope({kind_id:mir_kind_id('scope_ref'),unit_id:0,scope_id:0},4)
    @fn={scope:fn_scope,target:{unit:0,id:id},parameters:[],result_type:mir_type_id(result),signature:nil,values:[],blocks:[],entry:0}
    block(fn_scope)
  end
  def new_scope(parent=@fn[:scope],kind=7)
    sid=@next_scope_id;@next_scope_id+=1
    ref={kind_id:mir_kind_id('scope_ref'),unit_id:0,scope_id:sid}
    @scopes<<{kind_id:mir_kind_id('resolution_scope'),id:ref,origin:{kind_id:mir_kind_id('node_ref'),unit_id:0,node_id:sid},parent:parent,kind:kind,span:nil}
    ref
  end
  def block(scope=@fn[:scope])
    id=@fn[:blocks].length
    @fn[:blocks]<<{id:id,scope:scope,parameters:[],operations:[],terminator:nil}
    id
  end
  def value(type)
    id=@fn[:values].length
    @fn[:values]<<{id:id,type:mir_type_id(type),representation:nil,owner:nil,origin:nil}
    id
  end
  def parameter(type)
    v=value(type);@fn[:parameters]<<v;v
  end
  def phi(block,type='Int')
    v=value(type);@fn[:blocks][block][:parameters]<<v;v
  end
  def op(block,kind,type,operands=[],**attrs)
    op_id=mir_op_id(kind)
    attrs[:operator]=mir_binop_id(attrs[:operator]) if attrs.key?(:operator) && !attrs[:operator].nil?
    attrs[:mode]=mir_obs_id(attrs[:mode]) if op_id == MIR_OP['observe'] && attrs.key?(:mode) && !attrs[:mode].nil?
    attrs[:ownership]=mir_own_id(attrs[:ownership]) if attrs.key?(:ownership) && (attrs[:ownership].is_a?(String) || attrs[:ownership].is_a?(Symbol))
    attrs[:plain_property]=true if op_id == MIR_OP['property_read'] && !attrs.key?(:plain_property)
    v=value(type)
    @fn[:blocks][block][:operations]<<{op:op_id,result:v,operands:operands,attributes:attrs,edges:[],origin:nil}
    v
  end
  def int(n,b=0);op(b,'constant','Int',[],value:n);end
  def binary(op,a,b,block=0,type='Int');self.op(block,'binary',type,[a,b],operator:mir_binop_id(op));end
  def term(block,kind,operands=[],edges=[])
    @fn[:blocks][block][:terminator]={op:mir_op_id(kind),result:nil,operands:operands,attributes:{},edges:edges,origin:nil}
  end
  def edge(block,target,args=[]);term(block,'branch',[],[{target:target,arguments:args}]);end
  def branch(block,condition,left,right);term(block,'conditional_branch',[condition],[{target:left,arguments:[]},{target:right,arguments:[]}]);end
  def ret(v,b=0);term(b,'return',[v]);end
end
