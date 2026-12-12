# Native execution of MIR ownership, borrows, String16, Perceus reuse, worker
# deduplication, cleanup shadows, and lifetime-bounded regions.
#
# Usage:
#   OWNERSHIP_PIPELINE=/path/to/pipeline [MIR_DIR=/path/to/source-mir] OUT=/fresh/dir \
#     ruby test/real_ir_ownership_and_regions_test.rb
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require 'tmpdir'
require_relative 'support/real_ir_graph_fixture'
require_relative 'support/real_ir_physical_checks'

ROOT = File.expand_path('..', __dir__)
if ENV.key?('OUT') && !ENV['OUT'].to_s.empty?
  OUT = File.expand_path(ENV.fetch('OUT'))
  raise "fresh output directory required: #{OUT}" if File.exist?(OUT)
  FileUtils.mkdir_p(OUT)
else
  OUT = Dir.mktmpdir('hey-ownership-test-')
  at_exit { FileUtils.rm_rf(OUT) }
end

ENV['XDG_CACHE_HOME'] = File.join(OUT, 'xdg-cache')
ENV['JYT_CACHE_HOME'] = File.join(OUT, 'hey-cache')
ENV['JYT_PARSER_CACHE_DIR'] = File.join(OUT, 'hey-cache', 'parser')
ENV['JYT_ROOT'] = ROOT
ENV['JYT_STDLIB_PATH'] = File.join(ROOT, 'stdlib')
ENV['TMPDIR'] ||= Dir.tmpdir
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

DRIVER = File.expand_path(ENV.fetch('OWNERSHIP_PIPELINE', File.join(ROOT, 'build/jyt-selfc-pipeline-product')))

MIR_ENVELOPE = begin
  probe_hey = File.join(OUT, 'envelope_probe.jyt')
  probe_adm = File.join(OUT, 'envelope_probe.adm.json')
  probe_hir = File.join(OUT, 'envelope_probe.hir.json')
  File.write(probe_hey, "program\n  says 0\nend\n")
  _, e1, s1 = Open3.capture3(DRIVER, 'resolve-source', probe_hey, probe_adm)
  raise "envelope resolve-source failed: #{e1}" unless s1.success?
  _, e2, s2 = Open3.capture3(DRIVER, 'emit-hir', probe_adm, probe_hir)
  raise "envelope emit-hir failed: #{e2}" unless s2.success?
  hdr = JSON.parse(File.read(probe_hir))
  { format: 'hey-mir-artifact', version: 1, producer: hdr.fetch('producer'), source_identity: hdr.fetch('source_identity') }.freeze
end

MANAGED_REPS = %w[string16 managed_int bytes array object range callable actor dynamic].map { |r| mir_rep_id(r) }.freeze

def all_ops(fn)
  fn.fetch('blocks').flat_map { |b| b.fetch('operations') }
end

def ops_of_kind(fn, kind)
  all_ops(fn).select { |op| op.fetch('op') == MIR_OP.fetch(kind) }
end

def check_no_hidden_value_ids_in_cleanup(attrs)
  return unless attrs.is_a?(Hash) && attrs.key?('cleanup_shadow')
  shadow = attrs.fetch('cleanup_shadow')
  allowed = %w[store_result_slot clear_operands]
  extra = shadow.keys - allowed
  need(extra.empty?, "cleanup_shadow must carry slot metadata only, never raw SSA value IDs: #{extra.inspect}")
  (shadow['clear_operands'] || []).each do |entry|
    entry_extra = entry.keys - %w[operand_index slot_id timing]
    need(entry_extra.empty?, "clear_operands must carry operand_index/slot_id/timing only: #{entry_extra.inspect}")
  end
end

# Independent structural, SSA-dominance, borrow-ordering, region, and cleanup verifier
def verify_ownership(module_ir)
  need(module_ir['physical_planned'] == true && module_ir['ownership_planned'] == true, 'module must mark physical_planned and ownership_planned')
  scopes = module_ir.fetch('scopes')
  scope_ids = scopes.map { |s| s.fetch('id') }
  need(scope_ids.uniq.length == scope_ids.length, 'unique lexical scopes')

  definitions = module_ir.fetch('functions').to_h { |fn| [fn.fetch('target'), fn.fetch('signature')] }
  module_ir.fetch('targets').each do |link|
    if definitions.key?(link.fetch('target'))
      need(link.fetch('signature') == definitions.fetch(link.fetch('target')), 'link and definition signature must agree')
    end
  end

  module_ir.fetch('functions').each do |fn|
    need(fn['ownership_planned'] == true, 'every function must mark ownership_planned')
    values = fn.fetch('values')
    blocks = fn.fetch('blocks')
    entry = fn.fetch('entry')
    need(scope_ids.include?(fn.fetch('scope')), 'function scope declared')
    need(values.map { |v| v.fetch('id') } == (0...values.length).to_a, 'dense ownership value ids')
    need(blocks.map { |b| b.fetch('id') } == (0...blocks.length).to_a, 'dense ownership block ids')

    if fn.key?('cleanup_frame') && fn['cleanup_frame']
      slots = fn['cleanup_frame'].fetch('slots')
      slots.each_with_index do |slot, idx|
        need(slot.fetch('slot_id') == idx, 'dense cleanup slot_id')
        tag = slot['tag'] || slot['kind']
        need(%w[v S].include?(tag), 'compiled MIR admits only canonical v and S cleanup shadow kinds')
        need((slot.keys - %w[slot_id tag kind representation initialized_at_entry init_kind]).empty?,
             "cleanup_frame slot must not store SSA value ids: #{slot.keys.inspect}")
      end
    end

    defs = {}
    uses = Array.new(values.length) { [] }
    preds = Array.new(blocks.length) { [] }
    borrowed_views = {}
    borrowed_params = {}

    fn.fetch('parameters').zip(fn.fetch('signature').fetch('parameters')).each do |id, slot|
      defs[id] = [entry, -2]
      need(values.fetch(id).fetch('representation') == slot.fetch('representation'), 'parameter representation matches signature')
      borrowed_params[id] = true if slot.fetch('ownership') == mir_own_id('borrow') && MANAGED_REPS.include?(slot.fetch('representation'))
    end

    blocks.each do |block|
      b = block.fetch('id')
      need(scope_ids.include?(block['scope']), 'every block retains a declared lexical scope')
      need(!block.key?('borrow_owner_parameters'), 'block must not store raw SSA value IDs in borrow_owner_parameters')
      block.fetch('parameters').each do |v|
        need(!defs.key?(v), 'duplicate phi definition')
        defs[v] = [b, -1]
        v_entry = values.fetch(v)
        borrowed_params[v] = true if v_entry['borrow_owner_phi'] == true
        if v_entry['owner']
          owner_id = v_entry.fetch('owner')
          need(block.fetch('parameters').include?(owner_id) || defs.key?(owner_id), 'paired view phi must reference a real owner value')
          borrowed_views[v] = owner_id
        end
      end

      (block.fetch('operations') + [block.fetch('terminator')]).each_with_index do |op, pos|
        attrs = op.fetch('attributes')
        check_no_hidden_value_ids_in_cleanup(attrs)
        phys = attrs.fetch('physical')
        need(phys.fetch('operand_representations') == op.fetch('operands').map { |id| values.fetch(id).fetch('representation') },
             "operand representations mismatch on #{MIR_OP_NAME[op['op']]}")
        if op['result']
          rid = op.fetch('result')
          need(!defs.key?(rid), "duplicate value definition #{rid}")
          defs[rid] = [b, pos]
          need(phys.fetch('result_representation') == values.fetch(rid).fetch('representation'),
               "result representation mismatch on #{MIR_OP_NAME[op['op']]}")
        end

        need(!op.key?('kind'), 'MIR operation must not carry string .kind')
        kind = MIR_OP_NAME.fetch(op.fetch('op'))
        if %w[borrow_field borrow_index borrow_slice].include?(kind)
          need(phys.dig('ownership', 'result') == mir_own_id('borrowed'), "#{kind} must produce a zero-credit borrowed view")
          owner_id = op.fetch('operands').fetch(0)
          borrowed_views[op.fetch('result')] = owner_id
          if kind == 'borrow_index'
            owner_rep = values.fetch(owner_id).fetch('representation')
            need(owner_rep == mir_rep_id('array'), "borrow_index is legal on Array only, never #{owner_rep}")
            need(phys['operand_representations'] == [mir_rep_id('array'), mir_rep_id('i64')] && phys['runtime'].nil?, 'Array borrow_index must use closed pure-IR borrow_index_arr')
            need(phys['runtime'] != 'jyt_llvm_json_get_index_borrowed_value', 'never use TLS scratch borrower jyt_llvm_json_get_index_borrowed_value')
          end
        elsif kind == 'convert' && phys.dig('ownership', 'result') == mir_own_id('borrowed')
          borrowed_views[op.fetch('result')] = op.fetch('operands').fetch(0)
        elsif kind == 'end_borrow'
          need(op.fetch('operands').length == 2, 'end_borrow requires explicit [view, owner] operands')
          need(op['result'].nil?, 'end_borrow has no result')
        elsif kind == 'to_owned'
          need(op.fetch('operands').length >= 1, 'to_owned requires view operand')
          res_rep = values.fetch(op.fetch('result')).fetch('representation')
          if res_rep == mir_rep_id('string16')
            need(phys.dig('effects', 'allocates') == true && phys['runtime'].nil?, 'borrowed JytStr promotion must use closed allocating to_owned_str, never retain')
          else
            need(phys.dig('effects', 'allocates') == false && phys['runtime'].nil?, 'box promotion must use Perceus zero-clone retain')
          end
        elsif kind == 'retain'
          src = op.fetch('operands').fetch(0)
          need(!borrowed_views.key?(src), 'borrowed view must never be retained directly without to_owned')
          need(phys.dig('effects', 'allocates') == false && phys['runtime'].nil?, 'retain must never allocate')
        elsif kind == 'drop'
          src = op.fetch('operands').fetch(0)
          need(!borrowed_views.key?(src) && !borrowed_params.key?(src), "borrowed value #{src} must never be dropped")
        elsif kind == 'region_enter'
          need(phys['runtime'].nil?, 'region_enter uses closed region_enter')
          need(values.fetch(op.fetch('result')).fetch('representation') == mir_rep_id('region_token'), 'region_enter produces region_token')
        elsif kind == 'region_exit'
          need(phys['runtime'].nil?, 'region_exit uses closed region_exit')
          need(op.fetch('operands').length == 1 && values.fetch(op.fetch('operands')[0]).fetch('representation') == mir_rep_id('region_token'),
               'region_exit consumes region_token')
        end

        op.fetch('operands').each_with_index do |v, i|
          uses.fetch(v) << { 'block' => b, 'position' => pos, 'operand' => i, 'edge' => nil }
        end
        op.fetch('edges').each_with_index do |edge, ei|
          params = blocks.fetch(edge.fetch('target')).fetch('parameters')
          need(edge.fetch('arguments').length == params.length, 'edge arity matches target block parameters')
          edge.fetch('arguments').zip(params).each do |a, p|
            need(values.fetch(a).fetch('representation') == values.fetch(p).fetch('representation'), 'edge representation matches phi')
          end
          edge.fetch('arguments').each_with_index do |v, i|
            uses.fetch(v) << { 'block' => b, 'position' => pos, 'operand' => i, 'edge' => ei }
          end
          preds.fetch(edge.fetch('target')) << b
        end
      end

      # Intra-block ordering check: end_borrow([view, owner]) must strictly precede drop([owner])
      end_borrow_pos_by_owner = Hash.new { |h, k| h[k] = [] }
      drop_pos_by_owner = {}
      region_exit_positions = []
      block.fetch('operations').each_with_index do |op, pos|
        if op['op'] == MIR_OP['end_borrow']
          v_id, o_id = op['operands']
          end_borrow_pos_by_owner[o_id] << [pos, v_id]
        elsif op['op'] == MIR_OP['drop']
          drop_pos_by_owner[op['operands'][0]] = pos
        elsif op['op'] == MIR_OP['region_exit']
          region_exit_positions << pos
        end
      end
      end_borrow_pos_by_owner.each do |o_id, list|
        if drop_pos_by_owner.key?(o_id)
          dpos = drop_pos_by_owner[o_id]
          list.each do |eb_pos, v_id|
            need(eb_pos < dpos, "end_borrow of view #{v_id} (pos #{eb_pos}) must precede drop of owner #{o_id} (pos #{dpos})")
          end
        end
      end
      # Any drop / end_borrow in a region-closing block must precede region_exit
      unless region_exit_positions.empty?
        first_exit = region_exit_positions.min
        drop_pos_by_owner.each_value do |dpos|
          need(dpos < first_exit, "region-local drop (pos #{dpos}) must precede region_exit (pos #{first_exit})")
        end
      end
    end

    need(defs.keys.sort == (0...values.length).to_a, 'every value has exactly one definition')
    dom = Array.new(blocks.length) { (0...blocks.length).to_a }
    dom[entry] = [entry]
    loop do
      next_dom = dom.each_index.map do |b|
        if b == entry
          [entry]
        else
          avail = preds[b].reject(&:nil?)
          avail.empty? ? [b] : ([b] + avail.map { |p| dom[p] }.reduce { |a, c| a & c }).uniq.sort
        end
      end
      break if next_dom == dom
      dom = next_dom
    end
    uses.each_with_index do |sites, id|
      db, dp = defs.fetch(id)
      sites.each do |site|
        b = site.fetch('block')
        need(dom[b].include?(db) && (db != b || dp < site.fetch('position')),
             "value #{id} defined at (#{db},#{dp}) must dominate use at (#{b},#{site['position']})")
      end
    end
    need(fn.fetch('uses') == uses, 'ownership use index rebuilt exactly')
    need(fn.fetch('definitions').map { |d| [d.fetch('block'), d.fetch('position')] } == values.map { |v| defs.fetch(v.fetch('id')) },
         'ownership definition index rebuilt exactly')
  end
end

def run_analyze_mir(name)
  mir_path = File.join(OUT, "#{name}.mir.json")
  phys_path = File.join(OUT, "#{name}.physical.json")
  unless File.file?(phys_path)
    _, stderr_a, status_a = Open3.capture3(DRIVER, 'plan-mir', mir_path, phys_path)
    need(status_a.success?, "plan-mir failed for #{name}: #{stderr_a}")
  end
  JSON.parse(File.read(phys_path)).fetch('facts')
end

def run_plan_and_own(name, mod_hash)
  mir_path = File.join(OUT, "#{name}.mir.json")
  phys_path = File.join(OUT, "#{name}.physical.json")
  own_path = File.join(OUT, "#{name}.owned.json")
  File.write(mir_path, JSON.pretty_generate(mod_hash))

  _, stderr_p, status_p = Open3.capture3(DRIVER, 'plan-mir', mir_path, phys_path)
  File.write(File.join(OUT, "#{name}.plan.stderr"), stderr_p)
  need(status_p.success?, "plan-mir failed for #{name}: #{stderr_p}")
  physical = JSON.parse(File.read(phys_path))

  _, stderr_o, status_o = Open3.capture3(DRIVER, 'own-mir', phys_path, own_path)
  File.write(File.join(OUT, "#{name}.own.stderr"), stderr_o)
  need(status_o.success?, "own-mir failed for #{name}: #{stderr_o}")
  owned = JSON.parse(File.read(own_path))
  verify_ownership(owned)
  [physical, owned]
end

def build_module(graphs, targets: nil, entry: nil)
  links = targets || graphs.map do |g|
    t = g.fn[:target]
    { target: t, signature: nil, symbol: "hey_fn_u#{t[:unit]}_f#{t[:id]}" }
  end
  MIR_ENVELOPE.merge(scopes: Graph.module_scopes(graphs), functions: graphs.map(&:fn), targets: links, entry: entry)
end

cases = []
define_case = lambda do |name, &block|
  cases << [name, block]
end

# ---------------------------------------------------------------------------
# 1. Nested field borrows (r.a.b) + transitive owner liveness + death order
# ---------------------------------------------------------------------------
define_case.call('borrow_field_and_nested_chain') do
  g = Graph.new(0, 'Int')
  sub_a = g.op(0, 'record', 'Object', [], keys: [])
  rec_r = g.op(0, 'record', 'Object', [sub_a], keys: ['a'])
  # r is freshly owned inside g! Read v1 = r.a, v2 = v1.b, n = len(v2)
  v1 = g.op(0, 'property_read', 'Object', [rec_r], key: 'a')
  v2 = g.op(0, 'property_read', 'String', [v1], key: 'b')
  len_v = g.op(0, 'length', 'Int', [v2])
  g.ret(len_v)

  _, owned = run_plan_and_own('borrow_field_and_nested_chain', build_module([g]))
  fn = owned['functions'][0]
  bfields = ops_of_kind(fn, 'borrow_field')
  need(bfields.length == 2, "expected 2 borrow_field ops for r.a.b, got #{bfields.length}")
  need(ops_of_kind(fn, 'to_owned').empty?, 'non-escaping nested field borrow needs 0 to_owned')
  need(ops_of_kind(fn, 'retain').empty?, 'non-escaping nested field borrow needs 0 retains')

  b0_ops = fn['blocks'][0]['operations']
  eb_indices = b0_ops.each_index.select { |i| b0_ops[i]['op'] == MIR_OP['end_borrow'] }
  drop_indices = b0_ops.each_index.select { |i| b0_ops[i]['op'] == MIR_OP['drop'] }
  need(eb_indices.length >= 2, 'nested borrows must close explicitly with end_borrow')
  need(!drop_indices.empty?, 'freshly constructed record r must be dropped')
  # Deepest view (v2 from v1) must close BEFORE parent view (v1 from r), and all end_borrows BEFORE drop(r)!
  eb_ops = eb_indices.map { |i| b0_ops[i]['operands'] }
  eb_ops.each_cons(2) do |deeper, outer|
    need(deeper[1] == outer[0], "deepest view must end_borrow before outer view: #{eb_ops.inspect}")
  end
  r_drops = drop_indices.select { |i| b0_ops[i]['operands'] == [eb_ops.last[1]] }
  need(!r_drops.empty? && eb_indices.max < r_drops.min, 'all end_borrow ops on r must precede drop(r)')
  { borrow_fields: bfields.length, end_borrows: eb_indices.length, retains: 0 }
end

# ---------------------------------------------------------------------------
# 2. Simultaneous Array element borrows + scalar counted Range subscript
# ---------------------------------------------------------------------------
define_case.call('simultaneous_array_views_and_scalar_range_index') do
  g = Graph.new(0, 'Int')
  xs = g.parameter('Array')
  i0 = g.int(0)
  i1 = g.int(1)
  e0 = g.op(0, 'index', 'Object', [xs, i0])
  e1 = g.op(0, 'index', 'Object', [xs, i1])
  # Both e0 and e1 are simultaneously live JytValue* views across len(e0) + len(e1)!
  l0 = g.op(0, 'length', 'Int', [e0])
  l1 = g.op(0, 'length', 'Int', [e1])
  sum_l = g.binary('add', l0, l1)
  # Counted range indexing: (10..<20)[2] -> scalar i64 range_index_i64, NEVER borrow_index!
  r_start = g.int(10)
  r_end = g.int(20)
  rng = g.binary('range_half_open', r_start, r_end, 0, 'Range')
  idx2 = g.int(2)
  r_elem = g.op(0, 'index', 'Int', [rng, idx2])
  ans = g.binary('add', sum_l, r_elem)
  g.ret(ans)

  phys, owned = run_plan_and_own('simultaneous_array_views_and_scalar_range_index', build_module([g]))
  verify_physical(phys)
  fn = owned['functions'][0]
  bidx = ops_of_kind(fn, 'borrow_index')
  need(bidx.length == 2, "expected 2 simultaneous Array borrow_index ops, got #{bidx.length}")
  need(bidx.all? { |op| op['attributes']['physical']['operand_representations'] == [mir_rep_id('array'), mir_rep_id('i64')] && op['attributes']['physical']['runtime'].nil? },
       'Array borrow_index uses closed borrow_index_arr')
  range_idx_ops = all_ops(fn).select { |op| op['op'] == MIR_OP['index'] && op['attributes']['physical']['operand_representations'] == [mir_rep_id('range_i64'), mir_rep_id('i64')] }
  need(range_idx_ops.length == 1, 'counted Range subscript must lower to scalar range_index_i64')
  need(all_ops(fn).none? { |op| op['attributes']['physical']['runtime'] == 'jyt_llvm_json_get_index_borrowed_value' },
       'TLS single-slot borrower jyt_llvm_json_get_index_borrowed_value is strictly forbidden')
  # Both e0 and e1 must be used before either's owner dies; check 0 retains and >=2 end_borrows
  need(ops_of_kind(fn, 'retain').empty? && ops_of_kind(fn, 'to_owned').empty?, '0 retains/promotions for simultaneous borrowed reads')
  need(ops_of_kind(fn, 'end_borrow').length >= 2, 'simultaneous Array views close with end_borrow')
  { array_borrows: bidx.length, scalar_range_indices: range_idx_ops.length }
end

# ---------------------------------------------------------------------------
# 3. [view, owner] phi join across if/else + mixed view/owned split-edge twin
# ---------------------------------------------------------------------------
define_case.call('view_joins_and_split_edge_promotion') do
  # 3a: Both branches borrow JytStr slices from a shared String owner (s[0..2] vs s[1..3]), non-escaping join -> zero-copy view_phi!
  g1 = Graph.new(0, 'Int')
  cond = g1.parameter('Bool')
  s1 = g1.parameter('String')
  i0 = g1.int(0)
  i1 = g1.int(1)
  i2 = g1.int(2)
  left = g1.block(g1.new_scope)
  right = g1.block(g1.new_scope)
  join = g1.block
  v_phi = g1.phi(join, 'String')
  g1.branch(0, cond, left, right)
  v_left = g1.op(left, 'slice', 'String', [s1, i0, i2])
  v_right = g1.op(right, 'slice', 'String', [s1, i1, i2])
  g1.edge(left, join, [v_left])
  g1.edge(right, join, [v_right])
  res_len = g1.op(join, 'length', 'Int', [v_phi])
  g1.ret(res_len, join)

  # 3b: Left branch is borrowed JytStr slice s_param[0..2], right branch is owned String concat, returned -> split-edge to_owned_str ONLY on left!
  g2 = Graph.new(1, 'String')
  cond2 = g2.parameter('Bool')
  s_param = g2.parameter('String')
  j0 = g2.int(0)
  j2_len = g2.int(2)
  l2 = g2.block(g2.new_scope)
  r2_blk = g2.block(g2.new_scope)
  j2 = g2.block
  out_phi = g2.phi(j2, 'String')
  g2.branch(0, cond2, l2, r2_blk)
  borrowed_branch = g2.op(l2, 'slice', 'String', [s_param, j0, j2_len])
  sfx = g2.op(r2_blk, 'constant', 'String', [], value: '!')
  fresh_branch = g2.binary('add', s_param, sfx, r2_blk, 'String')
  g2.edge(l2, j2, [borrowed_branch])
  g2.edge(r2_blk, j2, [fresh_branch])
  g2.ret(out_phi, j2)

  # 3c: Box property_read across join uses O(1) RC retain (zero deep-clone to_owned)!
  g3 = Graph.new(2, 'Value')
  cond3 = g3.parameter('Bool')
  r_param = g3.parameter('Object')
  l3 = g3.block(g3.new_scope)
  r3_blk = g3.block(g3.new_scope)
  j3 = g3.block
  b_phi = g3.phi(j3, 'Value')
  g3.branch(0, cond3, l3, r3_blk)
  b_left = g3.op(l3, 'property_read', 'Value', [r_param], key: 'child')
  b_right = g3.op(r3_blk, 'record', 'Object', [], keys: [])
  g3.edge(l3, j3, [b_left])
  g3.edge(r3_blk, j3, [b_right])
  g3.ret(b_phi, j3)

  _, owned = run_plan_and_own('view_joins_and_split_edge_promotion', build_module([g1, g2, g3]))
  fn1 = owned['functions'][0]
  join_blk1 = fn1['blocks'][join]
  need(join_blk1['parameters'].length == 1, 'join of JytStr views from shared owner keeps single view_phi')
  vp_id = join_blk1['parameters'].first
  need(fn1['values'][vp_id]['owner'] == s1, 'view_phi records shared owner provenance on SSA value')
  need(ops_of_kind(fn1, 'to_owned').empty? && ops_of_kind(fn1, 'retain').empty?, 'shared-owner view join needs 0 promotions/retains')

  fn2 = owned['functions'][1]
  promotions = ops_of_kind(fn2, 'to_owned')
  need(promotions.length == 1, "mixed view/fresh join must promote ONLY the borrowed branch via to_owned, got #{promotions.length}")
  need(promotions[0]['attributes']['physical']['result_representation'] == mir_rep_id('string16') && promotions[0]['attributes']['physical'].dig('effects', 'allocates') == true, 'JytStr promotion uses allocating to_owned_str')

  fn3 = owned['functions'][2]
  need(ops_of_kind(fn3, 'to_owned').empty?, 'Perceus box property_read across join uses O(1) RC without deep-clone to_owned')
  { paired_join_params: join_blk1['parameters'].length, mixed_join_promotions: promotions.length }
end

# ---------------------------------------------------------------------------
# 4. Loop-carried borrowed view + recursive borrow-only callee (spec 1367)
# ---------------------------------------------------------------------------
define_case.call('loop_view_and_recursive_borrow_callee') do
  # 4a: Loop walking cur = cur.next while flag
  loop_g = Graph.new(0, 'Int')
  flag = loop_g.parameter('Bool')
  root = loop_g.parameter('Object')
  hdr = loop_g.block
  body = loop_g.block(loop_g.new_scope)
  exit_b = loop_g.block
  cur_phi = loop_g.phi(hdr, 'Object')
  init_child = loop_g.op(0, 'property_read', 'Object', [root], key: 'head')
  loop_g.edge(0, hdr, [init_child])
  loop_g.branch(hdr, flag, body, exit_b)
  nxt_child = loop_g.op(body, 'property_read', 'Object', [cur_phi], key: 'next')
  loop_g.edge(body, hdr, [nxt_child])
  final_len = loop_g.op(exit_b, 'length', 'Int', [cur_phi])
  loop_g.ret(final_len, exit_b)

  # 4b: Recursive borrow-only function check_tree(node) -> len(node.label) + check_tree(node.left)
  rec_g = Graph.new(1, 'Int')
  go = rec_g.parameter('Bool')
  node = rec_g.parameter('Object')
  base_b = rec_g.block(rec_g.new_scope)
  step_b = rec_g.block(rec_g.new_scope)
  rec_g.branch(0, go, step_b, base_b)
  lbl = rec_g.op(base_b, 'property_read', 'String', [node], key: 'label')
  lbl_len = rec_g.op(base_b, 'length', 'Int', [lbl])
  rec_g.ret(lbl_len, base_b)

  left_n = rec_g.op(step_b, 'property_read', 'Object', [node], key: 'left')
  sub_res = rec_g.op(step_b, 'call', 'Int', [go, left_n], target: rec_g.fn[:target], signature: nil)
  rec_g.ret(sub_res, step_b)

  _phys, owned = run_plan_and_own('loop_view_and_recursive_borrow_callee', build_module([loop_g, rec_g]))
  rec_facts = run_analyze_mir('loop_view_and_recursive_borrow_callee')['functions'][1]
  need(rec_facts['borrow_only_parameters'] == [true, true], "recursive tree reader must infer borrow_only_parameters: #{rec_facts['borrow_only_parameters'].inspect}")
  need(rec_facts['parameter_modes'] == [mir_own_id('none'), mir_own_id('borrow')], 'recursive tree reader parameters stay non-consuming (scalar none + Object borrow)')

  fn_loop = owned['functions'][0]
  fn_rec = owned['functions'][1]
  need(ops_of_kind(fn_loop, 'to_owned').empty? && ops_of_kind(fn_loop, 'retain').empty?, 'loop-carried borrow view needs 0 retains/promotions')
  need(ops_of_kind(fn_rec, 'to_owned').empty? && ops_of_kind(fn_rec, 'retain').empty?, 'recursive borrow-only call on n.left needs 0 retains/promotions')
  { loop_hdr_params: fn_loop['blocks'][hdr]['parameters'].length, recursive_borrow_only: rec_facts['borrow_only_parameters'] }
end

# ---------------------------------------------------------------------------
# 5. String16 (JytStr) 0/12/13/NUL constants, borrow_slice vs jyt_str_to_owned, coercion
# ---------------------------------------------------------------------------
define_case.call('string16_hey_str_contracts_and_slice_twins') do
  # Function 0: non-escaping slice + 0/12/13/NUL literals + String == / < + Value + ''
  g0 = Graph.new(0, 'Int')
  dyn_v = g0.parameter('Value')
  s0 = g0.op(0, 'constant', 'String', [], value: '')
  s12 = g0.op(0, 'constant', 'String', [], value: 'abcdefghijkl')
  s13 = g0.op(0, 'constant', 'String', [], value: 'abcdefghijklm')
  snul = g0.op(0, 'constant', 'String', [], value: "ab\x00cd")
  st = g0.int(1)
  ln = g0.int(8)
  local_sl = g0.op(0, 'slice', 'String', [s13, st, ln])
  sl_len = g0.op(0, 'length', 'Int', [local_sl])
  eq_b = g0.binary('equal', s12, snul, 0, 'Bool')
  lt_b = g0.binary('less', s0, s13, 0, 'Bool')
  coerced = g0.binary('add', dyn_v, s0, 0, 'String')
  coerced_len = g0.op(0, 'length', 'Int', [coerced])
  # Keep eq_b and lt_b live through branch
  t_blk = g0.block; f_blk = g0.block
  g0.branch(0, eq_b, t_blk, f_blk)
  sum_t = g0.binary('add', sl_len, coerced_len, t_blk)
  g0.ret(sum_t, t_blk)
  # Use lt_b on f_blk
  lt_t = g0.block; lt_f = g0.block
  g0.branch(f_blk, lt_b, lt_t, lt_f)
  g0.ret(sl_len, lt_t)
  g0.ret(coerced_len, lt_f)

  # Function 1: escaping slice twin -> MUST promote via jyt_str_to_owned, NEVER jyt_llvm_string_retain!
  g1 = Graph.new(1, 'String')
  src_s = g1.parameter('String')
  i_start = g1.int(2)
  i_len = g1.int(14)
  esc_sl = g1.op(0, 'slice', 'String', [src_s, i_start, i_len])
  g1.ret(esc_sl)

  phys, owned = run_plan_and_own('string16_hey_str_contracts_and_slice_twins', build_module([g0, g1]))
  verify_physical(phys)
  fn0 = owned['functions'][0]
  fn1 = owned['functions'][1]

  consts = ops_of_kind(fn0, 'constant').select { |op| op['attributes']['physical']['result_representation'] == mir_rep_id('string16') }
  need(consts.any? { |op| op['attributes']['physical']['literal']['byte_length'] == 0 }, 'empty String uses string16_empty_constant')
  need(consts.any? { |op| bl = op['attributes']['physical']['literal']['byte_length']; bl > 0 && bl <= 12 }, 'length <= 12 String uses string16_inline_constant')
  static13 = consts.find { |op| op['attributes']['physical']['literal']['byte_length'] == 13 }
  need(!static13.nil?, 'length 13 String uses string16_static_constant over immortal SDS')
  need(static13['attributes']['physical']['literal']['prefix_bytes'] == 'abcd'.bytes, 'long String literal carries 4-byte prefix')
  nul_const = consts.find { |op| op['attributes']['value'] == "ab\x00cd" }
  need(nul_const['attributes']['physical']['literal']['byte_length'] == 5, 'embedded NUL preserves exact 5-byte length')

  need(ops_of_kind(fn0, 'borrow_slice').length == 1, 'non-escaping slice lowers to borrow_slice')
  need(ops_of_kind(fn0, 'to_owned').empty?, 'non-escaping borrow_slice emits 0 to_owned_str')
  need(ops_of_kind(fn0, 'stringify').count { |op| op['attributes']['physical']['operand_representations'] == [mir_rep_id('dynamic')] } == 1, "Value + '' coerces via closed val_to_str")
  str_bins = ops_of_kind(fn0, 'binary').select { |op| op['attributes']['physical']['operand_representations'] == [mir_rep_id('string16'), mir_rep_id('string16')] }
  need(str_bins.any? { |op| op['attributes']['operator'] == mir_binop_id('equal') } && str_bins.any? { |op| op['attributes']['operator'] == mir_binop_id('less') },
       'String comparisons use closed str_equal / str_less')

  need(ops_of_kind(fn1, 'borrow_slice').length == 1, 'escaping slice starts as borrow_slice')
  fn1_promos = ops_of_kind(fn1, 'to_owned')
  need(fn1_promos.length == 1 && fn1_promos[0]['attributes']['physical']['result_representation'] == mir_rep_id('string16') && fn1_promos[0]['attributes']['physical'].dig('effects', 'allocates') == true,
       'escaping String slice must promote via closed to_owned_str')
  need(ops_of_kind(fn1, 'retain').empty?, 'borrowed JytStr must NEVER emit retain_str')
  { string16_constants: consts.length, non_escaping_promotions: 0, escaping_promotions: fn1_promos.length }
end

# ---------------------------------------------------------------------------
# 6. Contender B Layer-2 worker deduplication, <=8 cap, <=4 depth, wrapper suppression
# ---------------------------------------------------------------------------
define_case.call('contender_b_worker_dedup_caps_and_wrapper_suppression') do
  # Private helper `helper(x, unused_label)` called twice with i64 -> 1 linkonce_odr worker, unused param ignored, boxed wrapper suppressed!
  helper = Graph.new(1, 'Int')
  helper.fn[:private] = true
  px = helper.parameter('Int')
  _punused = helper.parameter('Value')
  z0 = helper.int(0)
  gt0 = helper.binary('greater', px, z0, 0, 'Bool')
  hb_t = helper.block; hb_f = helper.block
  helper.branch(0, gt0, hb_t, hb_f)
  c1 = helper.int(10, hb_t)
  sum_t = helper.binary('add', px, c1, hb_t)
  helper.ret(sum_t, hb_t)
  c2 = helper.int(20, hb_f)
  sum_f = helper.binary('add', px, c2, hb_f)
  helper.ret(sum_f, hb_f)

  # Private cap_callee(a, b, c, d) called with 9 distinct scalar/dynamic combinations -> capped at 8 workers!
  cap_callee = Graph.new(2, 'Int')
  cap_callee.fn[:private] = true
  pa = cap_callee.parameter('Value')
  pb = cap_callee.parameter('Value')
  pc = cap_callee.parameter('Value')
  pd = cap_callee.parameter('Value')
  # Touch all 4 parameters with truthy branches so none are unused
  la = cap_callee.op(0, 'truthy', 'Bool', [pa])
  lb = cap_callee.op(0, 'truthy', 'Bool', [pb])
  lc = cap_callee.op(0, 'truthy', 'Bool', [pc])
  ld = cap_callee.op(0, 'truthy', 'Bool', [pd])
  b_t = cap_callee.block; b_f = cap_callee.block
  cap_callee.branch(0, la, b_t, b_f)
  b_t2 = cap_callee.block; b_f2 = cap_callee.block
  cap_callee.branch(b_t, lb, b_t2, b_f2)
  b_t3 = cap_callee.block; b_f3 = cap_callee.block
  cap_callee.branch(b_t2, lc, b_t3, b_f3)
  b_t4 = cap_callee.block; b_f4 = cap_callee.block
  cap_callee.branch(b_t3, ld, b_t4, b_f4)
  [b_f, b_f2, b_f3, b_t4, b_f4].each_with_index { |blk, idx| v = cap_callee.int(idx, blk); cap_callee.ret(v, blk) }

  # Chain of 10 private functions d0..d9 to test transitive depth <= 8
  chain_graphs = (0...10).map do |idx|
    cg = Graph.new(10 + idx, 'Int')
    cg.fn[:private] = true
    cp = cg.parameter('Int')
    if idx < 9
      one = cg.int(1)
      nxt = cg.binary('add', cp, one)
      res = cg.op(0, 'call', 'Int', [nxt], target: { unit: 0, id: 10 + idx + 1 }, signature: nil)
      cg.ret(res)
    else
      cg.ret(cp)
    end
    cg
  end

  entry_g = Graph.new(0, 'Int')
  i_arg1 = entry_g.int(5)
  i_arg2 = entry_g.int(6)
  u_str = entry_g.op(0, 'constant', 'String', [], value: 'tag1')
  u_bool = entry_g.op(0, 'constant', 'Bool', [], value: true)
  c_first = entry_g.op(0, 'call', 'Int', [i_arg1, u_str], target: helper.fn[:target], signature: nil)
  c_second = entry_g.op(0, 'call', 'Int', [i_arg2, u_bool], target: helper.fn[:target], signature: nil)
  acc = entry_g.binary('add', c_first, c_second)

  # 9 distinct carrier combinations (Int i64 vs Bool bool) across 4 arguments -> 9 distinct keys > 8 cap!
  v_int = entry_g.int(1)
  v_bool = entry_g.op(0, 'constant', 'Bool', [], value: false)
  v_str = entry_g.op(0, 'constant', 'String', [], value: 'hi')
  combos = [
    [v_int, v_int, v_int, v_int],
    [v_int, v_int, v_int, v_bool],
    [v_int, v_int, v_bool, v_int],
    [v_int, v_int, v_bool, v_bool],
    [v_int, v_bool, v_int, v_int],
    [v_int, v_bool, v_int, v_bool],
    [v_int, v_bool, v_bool, v_int],
    [v_int, v_bool, v_bool, v_bool],
    [v_str, v_int, v_int, v_int]
  ]
  combos.each do |args|
    call_r = entry_g.op(0, 'call', 'Int', args, target: cap_callee.fn[:target], signature: nil)
    acc = entry_g.binary('add', acc, call_r)
  end

  chain_call = entry_g.op(0, 'call', 'Int', [v_int], target: chain_graphs[0].fn[:target], signature: nil)
  total = entry_g.binary('add', acc, chain_call)
  entry_g.ret(total)

  all_graphs = [entry_g, helper, cap_callee, *chain_graphs]
  mod = build_module(all_graphs, entry: entry_g.fn[:target])
  phys, owned = run_plan_and_own('contender_b_worker_dedup_caps_and_wrapper_suppression', mod)
  verify_physical(phys)

  meta = phys.fetch('worker_specialization')
  # Check helper(1): 1 worker emitted, linkage linkonce_odr, unused 2nd param ignored, general wrapper {0,1} suppressed!
  helper_workers = owned['functions'].select { |f| f['worker_of'] == { 'unit' => 0, 'id' => 1 } }
  need(helper_workers.length == 1, "expected 2 calls to helper with different unused arg types to dedup to 1 worker, got #{helper_workers.length}")
  hw_target = helper_workers[0]['target']
  hw_link = owned['targets'].find { |l| l['target'] == hw_target }
  need(hw_link['linkage'] == mir_link_id('linkonce_odr'), 'specialized worker must carry linkonce_odr linkage')
  need(helper_workers[0]['signature']['unused_parameters'] == [false, true], 'worker records unused parameter flag')
  need(owned['functions'].none? { |f| f['target'] == { 'unit' => 0, 'id' => 1 } },
       'unused private boxed wrapper for helper must be suppressed')

  # Check cap_callee(2): capped at <= 8 workers, general wrapper kept for 9th fallback call!
  cap_workers = owned['functions'].select { |f| f['worker_of'] == { 'unit' => 0, 'id' => 2 } }
  need(cap_workers.length == 8, "worker cap must stop at 8 workers per function, got #{cap_workers.length}")
  need(owned['functions'].any? { |f| f['target'] == { 'unit' => 0, 'id' => 2 } },
       'general wrapper stays alive when >=1 call falls back past the 8-worker cap')

  # Check specialization depth <= 8 across chain d0..d9
  max_depth = owned['functions'].map { |f| f['specialization_depth'] || 0 }.max
  need(max_depth <= 8, "specialization depth must be capped at <= 8, got #{max_depth}")
  need(meta['deduplicated_calls'] >= 1 && meta['specialization_fallbacks'] >= 2, "expected dedup & cap fallbacks in metadata: #{meta.inspect}")
  meta
end

# ---------------------------------------------------------------------------
# 7. Self-host closure: interleaved spreads + HeyRuntimeCallables + 6 blank builtins + 7 externs
# ---------------------------------------------------------------------------
define_case.call('selfhost_closure_builtins_externs_and_interleaved_spreads') do
  g = Graph.new(0, 'Int')
  arr_a = g.parameter('Array')
  arr_b = g.parameter('Array')
  obj_a = g.parameter('Object')
  obj_b = g.parameter('Object')
  dyn_x = g.parameter('Value')
  bytes_p = g.parameter('Bytes')
  dyn_idx = g.parameter('Int') # unbounded Int parameter!

  mid_val = g.int(42)
  # Interleaved array spread: [...arr_a, 42, ...arr_b]
  merged_arr = g.op(0, 'array', 'Array', [arr_a, mid_val, arr_b], spread_indices: [0, 2])
  # Interleaved record spread: {...obj_a, k: 42, ...obj_b}
  merged_obj = g.op(0, 'record', 'Object', [obj_a, mid_val, obj_b], keys: ['k'], spread_indices: [0, 2])

  # Closed MIR container/value builtins + extern fn IR links (zero HeyRuntimeCallables / magic FNV IDs)
  mk_ext = lambda do |id, sym, res_ty, c_sym, p_specs, r_spec, has_rng: false, rmin: 0, rmax: 0|
    map_sp = lambda do |sp|
      case sp
      when :boxed then [mir_rep_id('dynamic'), mir_type_id('Value'), mir_own_id('borrow'), false, false]
      when :bytes then [mir_rep_id('bytes'), mir_type_id('Bytes'), mir_own_id('borrow'), false, false]
      when :i64 then [mir_rep_id('i64'), mir_type_id('Int'), mir_own_id('none'), false, false]
      when :long then [mir_rep_id('i64'), mir_type_id('Int'), mir_own_id('none'), false, true]
      when :bool then [mir_rep_id('bool'), mir_type_id('Bool'), mir_own_id('none'), false, false]
      when :str then [mir_rep_id('string16'), mir_type_id('String'), mir_own_id('borrow'), true, false]
      end
    end
    ps = p_specs.map { |sp| map_sp.call(sp) }
    rr = map_sp.call(r_spec)
    r_own = mir_managed_rep?(rr[0]) ? mir_own_id('owned') : mir_own_id('none')
    {
      target: { unit: 9, id: id }, signature: nil, extern: true, symbol: sym, canonical_callee: sym,
      semantic_result: mir_type_id(res_ty),
      extern_abi: {
        unlowered: false, c_symbol: c_sym, cow_c_symbol: '', arity: p_specs.length, effects: 0,
        param_reps: ps.map { |x| x[0] }, param_types: ps.map { |x| x[1] }, param_owns: ps.map { |x| x[2] },
        param_sds: ps.map { |x| x[3] }, param_c_long: ps.map { |x| x[4] },
        result_rep: rr[0], result_type: mir_type_id(res_ty), result_own: r_own, result_sds: rr[3], result_c_long: rr[4],
        has_range: has_rng, range_min: rmin, range_max: rmax,
        intrinsic_op: 0, fkind: 0, nullable_type: 0, warn_kind: 0, seeds_actors: false
      }
    }
  end
  ext_targets = [
    mk_ext.call(1, 'Files.read_text', 'String', 'jyt_llvm_read_text_value', [:boxed], :boxed),
    mk_ext.call(3, 'JytPrelude.to_i_base', 'Int', 'jyt_llvm_value_to_i_boxed_base64', %i[boxed boxed], :i64),
    mk_ext.call(4, 'JytPrelude.bytes_value', 'Bytes', 'jyt_llvm_bytes_value', [:boxed], :bytes),
    mk_ext.call(5, 'JytPrelude.bytes_encoded', 'Bytes', 'jyt_llvm_bytes_encoding_value', %i[boxed boxed], :bytes),
    mk_ext.call(6, 'JytPrelude.text_value', 'String', 'jyt_llvm_text_boxed_value', [:boxed], :boxed),
    mk_ext.call(7, 'JytPrelude.text_decoded', 'String', 'jyt_llvm_text_encoding_boxed_value', %i[boxed boxed], :boxed),
    mk_ext.call(8, 'JytPrelude.parse_int', 'Int', 'jyt_llvm_parse_int_value_i64', [:boxed], :i64),
    mk_ext.call(9, 'JytPrelude.div', 'Value', 'jyt_llvm_div_value', %i[boxed boxed], :boxed),
    mk_ext.call(10, 'JytPrelude.path_exists', 'Bool', 'jyt_llvm_path_exists_i64', [:str], :bool),
    mk_ext.call(11, 'JytPrelude.env_cwd', 'String', 'jyt_llvm_env_cwd_string', [], :str),
    mk_ext.call(12, 'Bytes.at', 'Int', 'jyt_llvm_byte_at_value_i64', %i[bytes i64], :i64, has_rng: true, rmin: 0, rmax: 255),
    mk_ext.call(13, 'JytPrelude.to_i_base64', 'Int', 'jyt_llvm_value_to_i_base64', %i[boxed long], :long)
  ]

  tp_str = g.op(0, 'value_type', 'String', [dyn_x])
  pushed = g.op(0, 'container_push', 'Array', [merged_arr, tp_str])
  put_obj = g.op(0, 'container_put', 'Object', [merged_obj, tp_str, pushed])
  as_str = g.op(0, 'stringify', 'String', [put_obj])
  num_s = g.op(0, 'constant', 'String', [], value: '123')
  parsed_i = g.op(0, 'call', 'Int', [num_s], target: { unit: 9, id: 8 }, signature: nil)
  two_i = g.int(2)
  div_v = g.op(0, 'call', 'Value', [parsed_i, two_i], target: { unit: 9, id: 9 }, signature: nil)

  ex_b = g.op(0, 'call', 'Bool', [as_str], target: { unit: 9, id: 10 }, signature: nil)
  cwd_s = g.op(0, 'call', 'String', [], target: { unit: 9, id: 11 }, signature: nil)
  json_s = g.op(0, 'stringify', 'String', [div_v])
  b_at = g.op(0, 'index', 'Int', [bytes_p, dyn_idx])

  r_txt = g.op(0, 'call', 'String', [cwd_s], target: { unit: 9, id: 1 }, signature: nil)
  ti_val = g.op(0, 'value_to_i64', 'Int', [num_s])
  base16 = g.int(16)
  ti_b16 = g.op(0, 'call', 'Int', [num_s, base16], target: { unit: 9, id: 13 }, signature: nil)
  nil_base = g.op(0, 'constant', 'Nil', [], value: nil)
  ti_bnil = g.op(0, 'call', 'Int', [num_s, nil_base], target: { unit: 9, id: 3 }, signature: nil)
  bv = g.op(0, 'call', 'Bytes', [r_txt], target: { unit: 9, id: 4 }, signature: nil)
  utf8 = g.op(0, 'constant', 'String', [], value: 'utf-8')
  be = g.op(0, 'call', 'Bytes', [json_s, utf8], target: { unit: 9, id: 5 }, signature: nil)
  tv = g.op(0, 'call', 'String', [bv], target: { unit: 9, id: 6 }, signature: nil)
  td = g.op(0, 'call', 'String', [be, utf8], target: { unit: 9, id: 7 }, signature: nil)

  l_tv = g.op(0, 'length', 'Int', [tv])
  l_td = g.op(0, 'length', 'Int', [td])
  s1 = g.binary('add', b_at, ti_val)
  s2 = g.binary('add', ti_b16, ti_bnil)
  s3 = g.binary('add', l_tv, l_td)
  s4 = g.binary('add', s1, s2)
  s5 = g.binary('add', s4, s3)
  t_b = g.block; f_b = g.block
  g.branch(0, ex_b, t_b, f_b)
  g.ret(s5, t_b)
  g.ret(parsed_i, f_b)

  links = [{ target: g.fn[:target], signature: nil, symbol: 'hey_fn_u0_f0' }, *ext_targets]
  phys, owned = run_plan_and_own('selfhost_closure_builtins_externs_and_interleaved_spreads', build_module([g], targets: links))
  verify_physical(phys)
  fn = owned['functions'][0]

  need(ops_of_kind(fn, 'array_spread').length == 2, 'both interleaved [...arr_a, 42, ...arr_b] spreads lowered')
  need(ops_of_kind(fn, 'record_spread').length == 2, 'both interleaved {...obj_a, k: 42, ...obj_b} spreads lowered')
  need(!ops_of_kind(fn, 'value_type').empty?, 'expected pure-IR value_type op')
  need(!ops_of_kind(fn, 'stringify').empty?, 'expected pure-IR stringify op')
  need(!ops_of_kind(fn, 'index').empty?, 'expected pure-IR bytes index op')
  need(!ops_of_kind(fn, 'value_to_i64').empty?, 'expected pure-IR value_to_i64 op')
  expected_syms = %w[
    jyt_llvm_parse_int_value_i64
    jyt_llvm_div_value
    jyt_llvm_path_exists_i64
    jyt_llvm_env_cwd_string
    jyt_llvm_read_text_value
    jyt_llvm_bytes_value
    jyt_llvm_bytes_encoding_value
    jyt_llvm_text_boxed_value
    jyt_llvm_text_encoding_boxed_value
    jyt_llvm_value_to_i_base64
    jyt_llvm_value_to_i_boxed_base64
  ]
  expected_syms.each do |sym|
    need(!runtime_ops(fn, sym).empty?, "expected extern_call runtime symbol #{sym} to be selected")
  end
  exists_op = runtime_ops(fn, 'jyt_llvm_path_exists_i64').first
  need(exists_op['attributes']['physical'].dig('sds_bridge', 'arguments') == [true], 'str arg carries SDS bridge')
  cwd_op = runtime_ops(fn, 'jyt_llvm_env_cwd_string').first
  need(cwd_op['attributes']['physical'].dig('sds_bridge', 'adopt_result') == true, 'str return carries jyt_str_adopt_sds bridge')
  { pure_ir_ops_verified: 4, runtime_symbols_verified: expected_syms.length }
end

# ---------------------------------------------------------------------------
# 8. Perceus reuse positive (record/array/map/string) + live-loan negative twin!
# ---------------------------------------------------------------------------
define_case.call('perceus_reuse_positive_and_live_loan_negative_twin') do
  # 8a Positive:
  # - fresh unique record `{a: 1, b: 2}` updated via `{...r, b: 3}` -> reuse (jyt_llvm_json_reuse_open_take)
  # - fresh unique array `[10]` pushed via `push(arr, 20)` -> reuse (jyt_llvm_json_push_i64_owned)
  # - fresh unique object `{k: 1}` put via `put(m, 'k2', 2)` -> reuse (jyt_llvm_json_put_value_take_receiver)
  # - fresh non-static string `(dyn_s + '!') + '?'` -> reuse (jyt_llvm_string_append_owned)
  # - static string literal `'abcdefghijklm' + '?'` -> MUST NOT reuse immutable static literal!
  pos_g = Graph.new(0, 'Int')
  dyn_s = pos_g.parameter('String')
  dyn_i = pos_g.parameter('Int')
  v2 = pos_g.int(2); v3 = pos_g.int(3)
  rec1 = pos_g.op(0, 'record', 'Object', [dyn_i, v2], keys: %w[a b])
  rec2 = pos_g.op(0, 'record', 'Object', [rec1, v3], keys: ['b'], spread_indices: [0])
  l_rec = pos_g.op(0, 'length', 'Int', [rec2])

  arr1 = pos_g.op(0, 'array', 'Array', [dyn_i])
  arr2 = pos_g.op(0, 'container_push', 'Array', [arr1, v2])
  arr3 = pos_g.op(0, 'array', 'Array', [arr2, v3], spread_indices: [0])
  l_arr = pos_g.op(0, 'length', 'Int', [arr3])

  map1 = pos_g.op(0, 'record', 'Object', [dyn_i], keys: ['k'])
  k2 = pos_g.op(0, 'constant', 'String', [], value: 'k2')
  map2 = pos_g.op(0, 'container_put', 'Object', [map1, k2, v2])
  l_map = pos_g.op(0, 'length', 'Int', [map2])

  bang = pos_g.op(0, 'constant', 'String', [], value: '!')
  qmark = pos_g.op(0, 'constant', 'String', [], value: '?')
  fresh_s = pos_g.binary('add', dyn_s, bang, 0, 'String')
  appended_s = pos_g.binary('add', fresh_s, qmark, 0, 'String')
  l_str = pos_g.op(0, 'length', 'Int', [appended_s])

  static_lit = pos_g.op(0, 'constant', 'String', [], value: 'abcdefghijklm')
  no_reuse_s = pos_g.binary('add', static_lit, qmark, 0, 'String')
  l_lit = pos_g.op(0, 'length', 'Int', [no_reuse_s])

  s_a = pos_g.binary('add', l_rec, l_arr)
  s_b = pos_g.binary('add', l_map, l_str)
  s_c = pos_g.binary('add', s_a, s_b)
  s_d = pos_g.binary('add', s_c, l_lit)
  pos_g.ret(s_d)

  # 8b Negative Twin (Live Zero-Retain Loan into r across {...r, x: n_loan}!):
  # r = {old: sub, x: 0}; v = r.old; r2 = {...r, x: len(v)}; total = len(r2) + len(v)
  # Even though `r`'s last direct SSA use is the spread into `r2`, `v` is a live zero-retain view
  # borrowed from `r` used AFTER the spread! Reuse of `r` MUST BE FORBIDDEN!
  neg_g = Graph.new(1, 'Int')
  sub_obj = neg_g.op(0, 'record', 'Object', [], keys: [])
  zero = neg_g.int(0)
  r_orig = neg_g.op(0, 'record', 'Object', [sub_obj, zero], keys: %w[old x])
  v_loan = neg_g.op(0, 'property_read', 'Value', [r_orig], key: 'old')
  r_updated = neg_g.op(0, 'record', 'Object', [r_orig, zero], keys: ['x'], spread_indices: [0])
  l_upd = neg_g.op(0, 'length', 'Int', [r_updated])
  l_loan = neg_g.op(0, 'length', 'Int', [v_loan])
  neg_sum = neg_g.binary('add', l_upd, l_loan)
  neg_g.ret(neg_sum)

  # 8c Negative Array Twin (Live Zero-Retain Loan into a across [...a, 0] + len(elem_loan)!):
  neg_arr_g = Graph.new(2, 'Int')
  sub_elem = neg_arr_g.op(0, 'record', 'Object', [], keys: [])
  idx0 = neg_arr_g.int(0)
  a_orig = neg_arr_g.op(0, 'array', 'Array', [sub_elem])
  elem_loan = neg_arr_g.op(0, 'index', 'Value', [a_orig, idx0])
  a_updated = neg_arr_g.op(0, 'array', 'Array', [a_orig, idx0], spread_indices: [0])
  la_upd = neg_arr_g.op(0, 'length', 'Int', [a_updated])
  la_loan = neg_arr_g.op(0, 'length', 'Int', [elem_loan])
  neg_arr_sum = neg_arr_g.binary('add', la_upd, la_loan)
  neg_arr_g.ret(neg_arr_sum)

  _, owned = run_plan_and_own('perceus_reuse_positive_and_live_loan_negative_twin', build_module([pos_g, neg_g, neg_arr_g]))
  fn_pos = owned['functions'][0]
  fn_neg = owned['functions'][1]
  fn_neg_arr = owned['functions'][2]

  reuses_pos = ops_of_kind(fn_pos, 'reuse')
  need(reuses_pos.any? { |op| op['attributes']['physical']['orig_op'] == MIR_OP['object_seed'] && op['attributes']['physical']['result_representation'] == mir_rep_id('object') }, 'unique dead record spread selects closed obj_open_take reuse')
  need(reuses_pos.any? { |op| op['attributes']['physical']['orig_op'] == MIR_OP['array_seed'] && op['attributes']['physical']['result_representation'] == mir_rep_id('array') }, 'unique dead array spread-append selects closed arr_open_take')
  need(reuses_pos.any? { |op| !op['attributes'].key?('spread_indices') && op['attributes']['physical']['operand_representations'] == [mir_rep_id('array'), mir_rep_id('i64')] }, 'unique dead Array push selects i64_owned reuse')
  need(reuses_pos.any? { |op| !op['attributes'].key?('spread_indices') && op['attributes']['physical']['operand_representations'].first == mir_rep_id('object') && op['operands'].length == 3 }, 'unique dead Object put selects closed _take reuse')
  need(reuses_pos.any? { |op| op['attributes']['operator'] == mir_binop_id('add') && op['attributes']['physical']['result_representation'] == mir_rep_id('string16') }, 'unique dead non-static String concat selects closed str_append_owned')
  # Verify static literal concat stayed non-reused binary concat!
  str_concats = ops_of_kind(fn_pos, 'binary').select { |op| op['attributes']['operator'] == mir_binop_id('add') && op['attributes']['physical']['result_representation'] == mir_rep_id('string16') }
  need(str_concats.length == 2, 'initial dyn_s+! and static_lit+? stay closed str_concat')

  # Negative twins MUST forbid spread-reuse of live-loaned r and a (only fresh value carriers take `json_put_key_val_owned_take`)!
  neg_reuses = ops_of_kind(fn_neg, 'reuse')
  need(neg_reuses.none? { |op| op['attributes']['physical']['orig_op'] == MIR_OP['object_seed'] } && neg_reuses.all? { |op| op['attributes'].key?('key') },
       'live zero-retain loan into r MUST forbid Perceus obj_open_take reuse of r')
  need(ops_of_kind(fn_neg, 'record_spread').length == 1, 'live-loan twin preserves safe object_seed + record_spread')
  need(ops_of_kind(fn_neg_arr, 'reuse').empty?, 'live zero-retain loan into a MUST forbid Perceus reuse of a')
  need(ops_of_kind(fn_neg_arr, 'array_spread').length == 1, 'live-loan array twin preserves safe array_seed + array_spread')

  # Also check cleanup_frame + cleanup_slot protection on fn_pos for C runtime reuse/take consumed operands!
  need(fn_pos.dig('cleanup_frame', 'enabled') == true &&
       reuses_pos.all? { |op| (fn_pos['values'][op['operands'][0]]['cleanup_slot'] || -1) >= 0 },
       'C runtime take/reuse helpers protect consumed operands via caller cleanup_slot')
  { positive_reuses: reuses_pos.length, negative_twin_reuses: ops_of_kind(fn_neg, 'reuse').length }
end

# ---------------------------------------------------------------------------
# 9. Regions: word_records positive vs word_records_escapes negative twin + C runtime execution!
# ---------------------------------------------------------------------------
define_case.call('regions_word_records_twins_and_c_runtime_execution') do
  # Build exact SSA MIR for `records(n, seed)`, `total(rows)`, `word_records_main()`, and `word_records_escapes_main()`!
  # Function 0: records(n, seed) -> fresh Array of Objects
  rec_fn = Graph.new(0, 'Array')
  p_n = rec_fn.parameter('Int')
  p_seed = rec_fn.parameter('Int')
  init_out = rec_fn.op(0, 'array', 'Array', [])
  init_i = rec_fn.int(0)
  r_hdr = rec_fn.block
  r_body_scope = rec_fn.new_scope
  r_body = rec_fn.block(r_body_scope)
  r_exit = rec_fn.block
  out_phi = rec_fn.phi(r_hdr, 'Array')
  i_phi = rec_fn.phi(r_hdr, 'Int')
  rec_fn.edge(0, r_hdr, [init_out, init_i])
  cond_r = rec_fn.binary('less', i_phi, p_n, r_hdr, 'Bool')
  rec_fn.branch(r_hdr, cond_r, r_body, r_exit)
  w_prefix = rec_fn.op(r_body, 'constant', 'String', [], value: 'w')
  seed_plus_i = rec_fn.binary('add', p_seed, i_phi, r_body)
  word_val = rec_fn.binary('add', w_prefix, seed_plus_i, r_body, 'String')
  c31 = rec_fn.int(31, r_body); c97 = rec_fn.int(97, r_body)
  mul_v = rec_fn.binary('multiply', p_seed, c31, r_body)
  add_v = rec_fn.binary('add', mul_v, i_phi, r_body)
  weight_v = rec_fn.binary('modulo', add_v, c97, r_body)
  row_obj = rec_fn.op(r_body, 'record', 'Object', [word_val, weight_v], keys: %w[word weight])
  next_out = rec_fn.op(r_body, 'container_push', 'Array', [out_phi, row_obj])
  one_r = rec_fn.int(1, r_body)
  next_i = rec_fn.binary('add', i_phi, one_r, r_body)
  rec_fn.edge(r_body, r_hdr, [next_out, next_i])
  rec_fn.ret(out_phi, r_exit)

  # Function 1: total(rows) -> borrow-only summary returning Int!
  tot_fn = Graph.new(1, 'Int')
  p_rows = tot_fn.parameter('Array')
  init_sum = tot_fn.int(0)
  iter = tot_fn.op(0, 'iter_begin', 'Value', [p_rows])
  t_hdr = tot_fn.block
  t_body = tot_fn.block(tot_fn.new_scope)
  t_exit = tot_fn.block
  sum_phi = tot_fn.phi(t_hdr, 'Int')
  tot_fn.edge(0, t_hdr, [init_sum])
  has_more = tot_fn.op(t_hdr, 'iter_advance', 'Bool', [iter])
  tot_fn.branch(t_hdr, has_more, t_body, t_exit)
  cur_row = tot_fn.op(t_body, 'iter_current', 'Object', [iter])
  w_field = tot_fn.op(t_body, 'property_read', 'Int', [cur_row], key: 'weight')
  s_field = tot_fn.op(t_body, 'property_read', 'String', [cur_row], key: 'word')
  s_len = tot_fn.op(t_body, 'length', 'Int', [s_field])
  part = tot_fn.binary('add', sum_phi, w_field, t_body)
  next_sum = tot_fn.binary('add', part, s_len, t_body)
  tot_fn.edge(t_body, t_hdr, [next_sum])
  tot_fn.ret(sum_phi, t_exit)

  # Function 2: word_records positive main -> while i < 300 { set grand = grand + total(records(50, i)) }
  wr_main = Graph.new(2, 'Int')
  grand0 = wr_main.int(0)
  wi0 = wr_main.int(0)
  limit300 = wr_main.int(300)
  wr_hdr = wr_main.block
  wr_iter_scope = wr_main.new_scope
  wr_body = wr_main.block(wr_iter_scope)
  wr_exit = wr_main.block
  grand_phi = wr_main.phi(wr_hdr, 'Int')
  wi_phi = wr_main.phi(wr_hdr, 'Int')
  wr_main.edge(0, wr_hdr, [grand0, wi0])
  wr_cond = wr_main.binary('less', wi_phi, limit300, wr_hdr, 'Bool')
  wr_main.branch(wr_hdr, wr_cond, wr_body, wr_exit)
  n50 = wr_main.int(50, wr_body)
  built_rows = wr_main.op(wr_body, 'call', 'Array', [n50, wi_phi], target: rec_fn.fn[:target], signature: nil)
  iter_tot = wr_main.op(wr_body, 'call', 'Int', [built_rows], target: tot_fn.fn[:target], signature: nil)
  next_grand = wr_main.binary('add', grand_phi, iter_tot, wr_body)
  w_one = wr_main.int(1, wr_body)
  next_wi = wr_main.binary('add', wi_phi, w_one, wr_body)
  wr_main.edge(wr_body, wr_hdr, [next_grand, next_wi])
  wr_main.ret(grand_phi, wr_exit)

  # Function 3: word_records_escapes negative twin -> pushes rows into outer `all` across iterations!
  esc_main = Graph.new(3, 'Int')
  all0 = esc_main.op(0, 'array', 'Array', [])
  ei0 = esc_main.int(0)
  limit30 = esc_main.int(30)
  e_hdr = esc_main.block
  e_iter_scope = esc_main.new_scope
  e_body = esc_main.block(e_iter_scope)
  e_for_hdr = esc_main.block(e_iter_scope)
  e_for_body = esc_main.block(esc_main.new_scope(e_iter_scope))
  e_after_for = esc_main.block(e_iter_scope)
  e_exit = esc_main.block

  all_phi = esc_main.phi(e_hdr, 'Array')
  ei_phi = esc_main.phi(e_hdr, 'Int')
  esc_main.edge(0, e_hdr, [all0, ei0])
  e_cond = esc_main.binary('less', ei_phi, limit30, e_hdr, 'Bool')
  esc_main.branch(e_hdr, e_cond, e_body, e_exit)

  en50 = esc_main.int(50, e_body)
  e_rows = esc_main.op(e_body, 'call', 'Array', [en50, ei_phi], target: rec_fn.fn[:target], signature: nil)
  e_iter = esc_main.op(e_body, 'iter_begin', 'Value', [e_rows])
  all_inner_phi = esc_main.phi(e_for_hdr, 'Array')
  esc_main.edge(e_body, e_for_hdr, [all_phi])
  e_more = esc_main.op(e_for_hdr, 'iter_advance', 'Bool', [e_iter])
  esc_main.branch(e_for_hdr, e_more, e_for_body, e_after_for)

  e_row = esc_main.op(e_for_body, 'iter_current', 'Object', [e_iter])
  all_pushed = esc_main.op(e_for_body, 'container_push', 'Array', [all_inner_phi, e_row])
  esc_main.edge(e_for_body, e_for_hdr, [all_pushed])

  e_one = esc_main.int(1, e_after_for)
  next_ei = esc_main.binary('add', ei_phi, e_one, e_after_for)
  esc_main.edge(e_after_for, e_hdr, [all_inner_phi, next_ei])

  final_tot = esc_main.op(e_exit, 'call', 'Int', [all_phi], target: tot_fn.fn[:target], signature: nil)
  esc_main.ret(final_tot, e_exit)

  phys, owned = run_plan_and_own('regions_word_records_twins', build_module([rec_fn, tot_fn, wr_main, esc_main]))
  verify_physical(phys)

  # Verify F1/F2/F3 facts on `records` and `total`!
  wr_facts = run_analyze_mir('regions_word_records_twins')
  f_rec = wr_facts['functions'][0]
  f_tot = wr_facts['functions'][1]
  need(f_rec['fresh_result'] == true, 'records(n, seed) must prove F1 fresh_result == true')
  need(f_tot['borrow_only_parameters'] == [true], 'total(rows) must prove F2 borrow_only_parameters == [true]')
  # Note: inside `records(n, seed)`, `out` is a loop-carried accumulator phi -> MUST NOT wrap whole while loop in a region!
  need(ops_of_kind(owned['functions'][0], 'region_enter').empty?, 'accumulating loop inside records() must NOT open an accumulating region')

  # Positive `word_records_main`: MUST place region_enter + region_exit on `wr_iter_scope` (the while-body block), NEVER entry/whole-loop!
  fn_wr = owned['functions'][2]
  wr_enters = ops_of_kind(fn_wr, 'region_enter')
  wr_exits = ops_of_kind(fn_wr, 'region_exit')
  need(wr_enters.length == 1 && wr_exits.length == 1, "word_records loop body must place 1 region_enter/region_exit pair, got #{wr_enters.length}/#{wr_exits.length}")
  need(fn_wr['blocks'][0]['operations'].none? { |op| op['op'] == MIR_OP['region_enter'] }, 'region_enter must NOT wrap whole loop outside header')
  body_blk = fn_wr['blocks'][wr_body]
  need(body_blk['operations'].first['op'] == MIR_OP['region_enter'], 'region_enter opens at iteration scope entry')
  need(body_blk['operations'].last['op'] == MIR_OP['region_exit'], 'region_exit closes at iteration scope exit after drop')

  # Negative twin `word_records_escapes_main`: MUST place 0 regions because rows escape into outer `all`!
  fn_esc = owned['functions'][3]
  need(ops_of_kind(fn_esc, 'region_enter').empty? && ops_of_kind(fn_esc, 'region_exit').empty?,
       'word_records_escapes MUST NOT open an iteration region when elements escape to outer accumulator')

  # Now compile & execute C runtime verification against runtime/jyt_runtime_bundle.c!
  c_dir = File.join(OUT, 'c-runtime-check')
  FileUtils.mkdir_p(c_dir)
  c_src = File.join(c_dir, 'ownership_regions_harness.c')
  c_bin = File.join(c_dir, 'ownership_regions_harness')
  File.write(c_src, <<~'C')
    #include "jyt_runtime.h"
    #include "jyt_str.h"
    #include <assert.h>
    #include <stdio.h>
    #include <stdlib.h>
    #include <string.h>

    static JytValue *build_records(int64_t n, int64_t seed) {
      JytValue *out = jyt_llvm_json_array_literal_seed_value(0);
      for (int64_t i = 0; i < n; i++) {
        JytValue *num_box = jyt_llvm_int_value(seed + i);
        JytStr num_s = jyt_llvm_to_s_value_string(num_box);
        jyt_llvm_release_value_ptr(num_box);
        JytStr w_pre = jyt_str_from_bytes("w", 1);
        JytStr word = jyt_llvm_string_concat(&w_pre, &num_s);
        jyt_llvm_string_release(&num_s);

        JytValue *word_box = jyt_llvm_string_box(&word);
        jyt_llvm_string_release(&word);

        int64_t weight = ((seed * 31 + i) % 97 + 97) % 97;
        JytValue *rec = jyt_llvm_json_object_literal_seed_value(2);
        rec = jyt_llvm_json_put_key_value_owned(rec, "word", word_box);
        jyt_llvm_release_value_ptr(word_box);
        rec = jyt_llvm_json_put_key_i64_owned(rec, "weight", weight);
        out = jyt_llvm_json_push_value_take_receiver(out, rec);
        jyt_llvm_release_value_ptr(rec);
      }
      return out;
    }

    static int64_t sum_records_borrowed(JytValue *rows) {
      int64_t sum = 0;
      int64_t len = jyt_llvm_container_length_i64(rows);
      for (int64_t idx = 0; idx < len; idx++) {
        JytValue *row = jyt_llvm_index_read_index_borrowed_value(rows, idx);
        JytValue *w_view = jyt_llvm_json_plain_property_borrowed_value(row, "weight");
        JytValue *s_view = jyt_llvm_json_plain_property_borrowed_value(row, "word");
        sum += jyt_llvm_checked_int_i64(w_view) + jyt_llvm_container_length_i64(s_view);
      }
      return sum;
    }

    static int test_hey_str_and_cleanup_shadows(void) {
      JytStr s0 = jyt_str_empty();
      JytStr s12 = jyt_str_from_bytes("abcdefghijkl", 12);
      JytStr s13 = jyt_str_from_bytes("abcdefghijklm_long_payload", 26);
      JytStr snul = jyt_str_from_bytes("ab\0cd", 5);
      if (jyt_str_length(&s0) != 0 || jyt_str_length(&s12) != 12 || jyt_str_length(&s13) != 26 || jyt_str_length(&snul) != 5) return 10;
      if (!jyt_str_has_nul(&snul)) return 11;

      /* Borrowed long slice (>12B) + jyt_str_to_owned survival after parent release! */
      JytStr view = jyt_str_slice(&s13, 2, 16);
      if (jyt_str_class(&view) != JYT_STR_BORROWED) return 12;
      JytStr owned_copy = jyt_str_to_owned(&view);
      if (jyt_str_class(&owned_copy) != JYT_STR_OWNED) return 13;
      /* End borrow of view, then drop owner s13; owned_copy MUST remain valid! */
      jyt_llvm_string_release(&s13);
      if (memcmp(jyt_str_data(&owned_copy), "cdefghijklm_long", 16) != 0) return 14;
      jyt_llvm_string_release(&owned_copy);

      /* Cleanup shadow frame ('v' + 'S') under simulated failure unwind! */
      JytRuntimeRecovery rec;
      jyt_runtime_recovery_push(&rec);
      if (JYT_RUNTIME_RECOVERY_MARK(&rec) == 0) {
        JytValue *v_slot = jyt_llvm_json_object_literal_seed_value(1);
        JytStr s_slot = jyt_str_from_bytes("0123456789abcdef_owned_str", 26);
        void *slots[2] = { &v_slot, &s_slot };
        const char kinds[2] = { 'v', 'S' };
        JytFrameCleanup frame;
        jyt_frame_cleanup_push(&frame, slots, kinds, 2);
        jyt_runtime_error_range("simulated_unwind", 16);
      } else {
        jyt_runtime_recovery_pop(&rec, 1);
      }
      return 0;
    }

    int main(int argc, char **argv) {
      jyt_runtime_init();
      int mode = argc > 1 ? atoi(argv[1]) : 0;
      if (mode == 0) {
        /* Positive word_records: 300 iterations with per-iteration region_enter / region_exit! */
        int64_t grand = 0;
        for (int64_t i = 0; i < 300; i++) {
          void *rgn = jyt_region_push();
          JytValue *rows = build_records(50, i);
          grand += sum_records_borrowed(rows);
          jyt_llvm_release_value_ptr(rows);
          jyt_region_pop(rgn);
        }
        int rc = test_hey_str_and_cleanup_shadows();
        if (rc != 0) return rc;
        printf("grand=%lld\n", (long long)grand);
      } else {
        /* Escaping word_records_escapes: 0 regions placed; Perceus push_value_take_receiver into outer `all`! */
        JytValue *all = jyt_llvm_json_array_literal_seed_value(0);
        for (int64_t i = 0; i < 30; i++) {
          JytValue *rows = build_records(50, i);
          int64_t n = jyt_llvm_container_length_i64(rows);
          for (int64_t j = 0; j < n; j++) {
            JytValue *row_view = jyt_llvm_index_read_index_borrowed_value(rows, j);
            JytValue *row_owned = jyt_llvm_box_retain(row_view);
            all = jyt_llvm_json_push_value_take_receiver(all, row_owned);
            jyt_llvm_release_value_ptr(row_owned);
          }
          jyt_llvm_release_value_ptr(rows);
        }
        int64_t total = sum_records_borrowed(all);
        jyt_llvm_release_value_ptr(all);
        printf("escaped_total=%lld\n", (long long)total);
      }
      return 0;
    }
  C

  tls_cflags, _, s_cf = Open3.capture3(File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags'), 'cflags')
  tls_libs, _, s_lb = Open3.capture3(File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags'), 'libs')
  need(s_cf.success? && s_lb.success?, 'jayotee-openssl-flags must succeed')

  prebuilt_rt = File.join(ROOT, 'build/jyt_runtime.o')
  if File.file?(prebuilt_rt)
    rt_obj = prebuilt_rt
  else
    rt_obj = File.join(c_dir, 'hey_runtime.o')
    _, err1, st1 = Open3.capture3('clang', '-std=c11', '-O2', '-pthread', *tls_cflags.split, '-DHEY_VERSION="0.99.613a"',
                                  '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{ROOT}/runtime", '-ffunction-sections', '-fdata-sections',
                                  '-c', "#{ROOT}/runtime/jyt_runtime_bundle.c", '-o', rt_obj)
    need(st1.success?, "runtime compile failed: #{err1}")
  end
  extra_objs = []
  if File.file?("#{ROOT}/runtime/hey_compiler_nodes_bundle.c")
    cn_obj = File.join(c_dir, 'hey_compiler_nodes.o')
    _, err2, st2 = Open3.capture3('clang', '-std=c11', '-O2', '-pthread', '-DHEY_VERSION="0.99.608a"',
                                  "-I#{ROOT}/runtime", "-I#{ROOT}/compiler/generated", '-ffunction-sections', '-fdata-sections',
                                  '-c', "#{ROOT}/runtime/hey_compiler_nodes_bundle.c", '-o', cn_obj)
    need(st2.success?, "compiler nodes compile failed: #{err2}")
    extra_objs << cn_obj
  end
  dead_strip_flag = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'
  _, err3, st3 = Open3.capture3('clang', '-std=c11', '-O2', '-pthread', *tls_cflags.split, "-I#{ROOT}/runtime",
                                c_src, rt_obj, *extra_objs, dead_strip_flag, *tls_libs.split, '-lm', '-o', c_bin)
  need(st3.success?, "harness link failed: #{err3}")

  expected_grand = (0...300).sum do |i|
    (0...50).sum { |j| ((i * 31 + j) % 97) + 1 + (i + j).to_s.bytesize }
  end
  expected_escaped = (0...30).sum do |i|
    (0...50).sum { |j| ((i * 31 + j) % 97) + 1 + (i + j).to_s.bytesize }
  end

  out_pos, err_pos, st_pos = Open3.capture3({ 'JYT_REGION_STATS' => '1', 'JYT_RC_ASSERT' => '1' }, c_bin, '0')
  need(st_pos.success?, "positive C runtime run failed (exit #{st_pos.exitstatus}): #{err_pos}")
  need(out_pos.include?("grand=#{expected_grand}"), "unexpected word_records sum (expected #{expected_grand}): #{out_pos.strip}")
  need(err_pos.include?('opened=300') && err_pos.include?('outlived=0'),
       "expected JYT_REGION_STATS opened=300 and outlived=0, got: #{err_pos.strip}")

  out_esc, err_esc, st_esc = Open3.capture3({ 'JYT_REGION_STATS' => '1', 'JYT_RC_ASSERT' => '1' }, c_bin, '1')
  need(st_esc.success?, "escaping C runtime run failed (exit #{st_esc.exitstatus}): #{err_esc}")
  need(out_esc.include?("escaped_total=#{expected_escaped}"), "unexpected word_records_escapes sum (expected #{expected_escaped}): #{out_esc.strip}")
  need(err_esc.include?('opened=0') && err_esc.include?('outlived=0'),
       "expected JYT_REGION_STATS opened=0 and outlived=0 on escaping twin, got: #{err_esc.strip}")

  { positive_regions: wr_enters.length, escaping_regions: 0, runtime_stats: err_pos.strip }
end

# ---------------------------------------------------------------------------
# 10. All 19 real source MIR fixtures through plan-mir -> own-mir!
# ---------------------------------------------------------------------------
define_case.call('source_19_fixtures_ownership_closure') do
  mir_dir = ENV['MIR_DIR']
  unless mir_dir && Dir.exist?(mir_dir)
    mir_dir = File.join(OUT, 'generated-source-mir')
    FileUtils.mkdir_p(mir_dir)
    fixture_names = %w[
      local_chain local_bool local_snapshot arithmetic boolean float dynamic_parameter
      branch_merge while_sum branch_early_return branch_nested_local_call short_circuit
      dynamic_comparison index_unknown bytes_literal range_value intermediate_overflow
      huge_exact_integer negate_minimum
    ]
    fixture_names.each do |fname|
      src = File.join(ROOT, "test/fixtures/compiler/real_ir_correction/#{fname}.jyt")
      adm = File.join(mir_dir, "#{fname}.admitted.json")
      hir = File.join(mir_dir, "#{fname}.hir.json")
      mir = File.join(mir_dir, "#{fname}.mir.json")
      [['resolve-source', src, adm], ['emit-hir', adm, hir], ['lower-mir', hir, mir]].each do |ph, inp, outp|
        _, err, st = Open3.capture3(DRIVER, ph, inp, outp)
        need(st.success?, "#{ph} failed on #{fname}: #{err}")
      end
    end
  end

  inputs = Dir.glob(File.join(mir_dir, '*.mir.json')).sort
  need(inputs.length == 19, "expected 19 source MIR fixtures, got #{inputs.length}")
  src_out = File.join(OUT, 'source-owned')
  FileUtils.mkdir_p(src_out)
  planned_count = 0
  inputs.each do |inp|
    fname = File.basename(inp, '.mir.json')
    phys_p = File.join(src_out, "#{fname}.physical.json")
    own_p = File.join(src_out, "#{fname}.owned.json")
    _, ep, sp = Open3.capture3(DRIVER, 'plan-mir', inp, phys_p)
    need(sp.success?, "plan-mir failed on source fixture #{fname}: #{ep}")
    _, eo, so = Open3.capture3(DRIVER, 'own-mir', phys_p, own_p)
    need(so.success?, "own-mir failed on source fixture #{fname}: #{eo}")
    owned = JSON.parse(File.read(own_p))
    verify_ownership(owned)
    planned_count += 1
  end
  { source_fixtures_owned: planned_count }
end

# ---------------------------------------------------------------------------
# 11. Negative IR mutation controls: verify_ownership rejects forged/broken plans
# ---------------------------------------------------------------------------
define_case.call('negative_ownership_verifier_mutation_controls') do
  base_owned = JSON.parse(File.read(File.join(OUT, 'borrow_field_and_nested_chain.owned.json')))
  rgn_owned = JSON.parse(File.read(File.join(OUT, 'regions_word_records_twins.owned.json')))

  expect_reject = lambda do |label, mutated, substring|
    rejected = false
    begin
      verify_ownership(mutated)
    rescue => e
      need(e.message.include?(substring), "expected #{label} rejection matching #{substring.inspect}, got: #{e.message}")
      rejected = true
    end
    need(rejected, "verifier failed to reject mutated IR: #{label}")
  end

  # 11a: Hidden raw SSA value ID in cleanup_shadow
  m1 = JSON.parse(JSON.generate(base_owned))
  m1['functions'][0]['blocks'][0]['operations'][0]['attributes']['cleanup_shadow'] = { 'owner_value_id' => 1 }
  expect_reject.call('hidden_value_id_in_cleanup', m1, 'cleanup_shadow must carry slot metadata only')

  # 11b: end_borrow ordered AFTER drop(owner)
  m2 = JSON.parse(JSON.generate(base_owned))
  ops2 = m2['functions'][0]['blocks'][0]['operations']
  eb_i = ops2.rindex { |op| op['op'] == MIR_OP['end_borrow'] }
  eb_owner = ops2[eb_i]['operands'][1]
  dr_i = ops2.index { |op| op['op'] == MIR_OP['drop'] && op['operands'][0] == eb_owner }
  ops2[eb_i], ops2[dr_i] = ops2[dr_i], ops2[eb_i]
  expect_reject.call('end_borrow_after_drop', m2, 'must precede drop of owner')

  # 11c: Borrowed view dropped directly
  m3 = JSON.parse(JSON.generate(base_owned))
  ops3 = m3['functions'][0]['blocks'][0]['operations']
  bf_op = ops3.find { |op| op['op'] == MIR_OP['borrow_field'] }
  dr_op = ops3.reverse.find { |op| op['op'] == MIR_OP['drop'] }
  dr_op['operands'] = [bf_op['result']]
  dr_op['attributes']['physical']['operand_representations'] = [m3['functions'][0]['values'][bf_op['result']]['representation']]
  expect_reject.call('drop_borrowed_view', m3, 'must never be dropped')

  # 11d: TLS scratch borrower jyt_llvm_json_get_index_borrowed_value on borrow_index
  arr_owned = JSON.parse(File.read(File.join(OUT, 'simultaneous_array_views_and_scalar_range_index.owned.json')))
  m4 = JSON.parse(JSON.generate(arr_owned))
  bi_op = m4['functions'][0]['blocks'][0]['operations'].find { |op| op['op'] == MIR_OP['borrow_index'] }
  bi_op['attributes']['physical']['runtime'] = 'jyt_llvm_json_get_index_borrowed_value'
  expect_reject.call('tls_scratch_borrower', m4, 'borrow_index_arr')

  # 11e: String16 promotion claiming non-allocating retain instead of allocating to_owned_str
  str_owned = JSON.parse(File.read(File.join(OUT, 'string16_hey_str_contracts_and_slice_twins.owned.json')))
  m5 = JSON.parse(JSON.generate(str_owned))
  to_op = m5['functions'][1]['blocks'][0]['operations'].find { |op| op['op'] == MIR_OP['to_owned'] }
  to_op['attributes']['physical']['effects']['allocates'] = false
  expect_reject.call('string_retain_as_promotion', m5, 'to_owned_str')

  # 11f: Region-local drop ordered AFTER region_exit
  m6 = JSON.parse(JSON.generate(rgn_owned))
  wr_fn = m6['functions'][2]
  rgn_blk = wr_fn['blocks'].find { |b| b['operations'].any? { |op| op['op'] == MIR_OP['region_exit'] } }
  rops = rgn_blk['operations']
  ex_i = rops.index { |op| op['op'] == MIR_OP['region_exit'] }
  ld_i = rops.rindex { |op| op['op'] == MIR_OP['drop'] }
  if ld_i
    rops[ex_i], rops[ld_i] = rops[ld_i], rops[ex_i]
  else
    en_op = rops.find { |op| op['op'] == MIR_OP['region_enter'] }
    en_op['attributes'].delete('zero_rc')
    z_val_id = wr_fn['values'].find_index { |v| v.key?('zero_rc_tok') }
    wr_fn['values'][z_val_id].delete('zero_rc_tok')
    z_rep = wr_fn['values'][z_val_id]['representation']
    drop_contract = { 'runtime' => nil, 'operand_representations' => [z_rep], 'result_representation' => mir_rep_id('void'),
                      'effects' => { 'may_fail' => false, 'allocates' => false },
                      'ownership' => { 'operands' => [mir_own_id('consume')], 'result' => mir_own_id('none') } }
    rops.insert(ex_i + 1, { 'op' => MIR_OP['drop'], 'result' => nil, 'operands' => [z_val_id], 'attributes' => { 'physical' => drop_contract }, 'edges' => [], 'origin' => nil })
  end
  expect_reject.call('drop_after_region_exit', m6, 'region_exit')

  { negative_controls_rejected: 6 }
end

# ---------------------------------------------------------------------------
# 12. Escaping boxed to_owned from inner if-scope + in-place record reuse
# ---------------------------------------------------------------------------
define_case.call('escaping_boxed_to_owned_and_inplace_reuse_soundness') do
  src_path = File.join(OUT, 'repro_v39_to_owned_escape.jyt')
  bin_path = File.join(OUT, 'repro_v39_to_owned_escape_bin')
  File.write(src_path, <<~'HEY')
    fn lookup_svc(url)
      return {site: 'hbo.com'}
    end

    fn rebuild_meta(url)
      let base = {url: url, count: 1}
      if url != ''
        set base = {...base, active: true}
      end
      return base
    end

    fn website_text(label, url)
      let owner = label
      let svc = lookup_svc(url)
      if svc != nil
        if has?(svc, 'site')
          set owner = svc.site
        end
      end
      let meta = rebuild_meta(url)
      return label + ':' + owner + ':' + to_s(meta.active)
    end

    program
      says website_text('HBO', 'https://hbo.com')
    end
  HEY

  hey_bin = File.join(ROOT, 'bin/jayotee')
  env = { 'JYT_PIPELINE_BIN' => DRIVER, 'JYT_ROOT' => ROOT, 'JYT_RC_ASSERT' => '1' }
  _, check_err, check_st = Open3.capture3(env, hey_bin, 'check', src_path)
  need(check_st.success?, "hey check failed on escaping boxed to_owned repro: #{check_err}")

  _, build_err, build_st = Open3.capture3(env, hey_bin, 'build', '--keep-ir', src_path, '-o', bin_path)
  need(build_st.success?, "hey build failed on escaping boxed to_owned repro: #{build_err}")

  out, run_err, run_st = Open3.capture3(env, bin_path)
  need(run_st.success?, "compiled binary failed under JYT_RC_ASSERT=1: #{run_err}")
  need(out == "HBO:hbo.com:true\n", "unexpected output: #{out.inspect}")
  { output: out.strip }
end

# ---------------------------------------------------------------------------
# 13. [000.82] Cleanup-slot coalescing, move shadow elision, non-unwinding leaf
#     frame elision, and JytMirVerify aliased-live-slot rejection!
# ---------------------------------------------------------------------------
define_case.call('cleanup_slot_coalescing_move_elision_and_aliased_slot_gate') do
  # 13a: Sequential temporaries coalesce into reused v/S slots; pure non-unwinding leaf elides frame
  seq_g = Graph.new(0, 'Int')
  tag_s = seq_g.parameter('String')
  dyn_i = seq_g.parameter('Int')
  dyn_k = seq_g.parameter('Value')
  mask = seq_g.int(1023)
  r1 = seq_g.op(0, 'record', 'Object', [dyn_i], keys: ['k'])
  n1 = seq_g.binary('bit_and', seq_g.op(0, 'length', 'Int', [r1]), mask)
  r2 = seq_g.op(0, 'record', 'Object', [n1], keys: ['k'])
  n2 = seq_g.binary('bit_and', seq_g.op(0, 'length', 'Int', [r2]), mask)
  r3 = seq_g.op(0, 'record', 'Object', [n2], keys: ['k'])
  n3 = seq_g.binary('bit_and', seq_g.op(0, 'length', 'Int', [r3]), mask)
  r4_base = seq_g.op(0, 'record', 'Object', [n3], keys: ['k'])
  r4 = seq_g.op(0, 'container_put', 'Object', [r4_base, dyn_k, dyn_i])
  n4 = seq_g.binary('bit_and', seq_g.op(0, 'length', 'Int', [r4]), mask)
  lit_a = seq_g.op(0, 'constant', 'String', [], value: 'alpha_long_heap_literal_1')
  s1 = seq_g.binary('add', tag_s, lit_a, 0, 'String')
  ls1 = seq_g.op(0, 'length', 'Int', [s1])
  lit_b = seq_g.op(0, 'constant', 'String', [], value: 'beta_long_heap_literal_2')
  s2 = seq_g.binary('add', tag_s, lit_b, 0, 'String')
  ls2 = seq_g.op(0, 'length', 'Int', [s2])
  sum1 = seq_g.binary('add', n1, n2)
  sum2 = seq_g.binary('add', n3, n4)
  sum3 = seq_g.binary('add', ls1, ls2)
  sum4 = seq_g.binary('add', sum1, sum2)
  total = seq_g.binary('add', sum4, sum3)
  seq_g.ret(total)

  # Pure non-unwinding leaf: allocates boxed Int + String16 literal, zero fallible/unwinding ops
  leaf_g = Graph.new(1, 'String')
  flag_p = leaf_g.parameter('Bool')
  tb = leaf_g.block; fb = leaf_g.block
  leaf_g.branch(0, flag_p, tb, fb)
  s_true = leaf_g.op(tb, 'constant', 'String', [], value: 'pure_leaf_branch_true_long_heap')
  leaf_g.ret(s_true, tb)
  s_false = leaf_g.op(fb, 'constant', 'String', [], value: 'pure_leaf_branch_false_long_heap')
  leaf_g.ret(s_false, fb)

  # Function with two simultaneously live escaping heap records (for negative aliased-slot mutation test!)
  live2_g = Graph.new(2, 'Object')
  live2_p = live2_g.parameter('Int')
  k_s = live2_g.parameter('Value')
  la = live2_g.op(0, 'record', 'Object', [live2_p], keys: ['a'])
  lb = live2_g.op(0, 'record', 'Object', [live2_p], keys: ['b'])
  # Force fallible op while both escaping `la` and `lb` are live, then return `{a: la2, b: lb}`
  la2 = live2_g.op(0, 'container_put', 'Object', [la, k_s, live2_p])
  ret_obj = live2_g.op(0, 'record', 'Object', [la2, lb], keys: %w[a b])
  live2_g.ret(ret_obj)

  _, owned = run_plan_and_own('cleanup_slot_coalescing_suite', build_module([seq_g, leaf_g, live2_g]))
  fn_seq = owned['functions'][0]
  fn_leaf = owned['functions'][1]
  fn_live2 = owned['functions'][2]

  # Verify 4 sequential objects + 2 sequential strings coalesced tightly (<= 3 slots total vs >= 10 uncoalesced!)
  seq_slots = fn_seq['cleanup_frame']['count']
  need(seq_slots >= 1 && seq_slots <= 4, "expected sequential temporaries to coalesce to <= 4 slots, got #{seq_slots}")

  # Verify coalesced `move` ops carry no redundant cleanup_shadow
  coalesced_moves = ops_of_kind(fn_seq, 'move').select do |op|
    s_src = fn_seq['values'][op['operands'][0]]['cleanup_slot']
    s_dst = fn_seq['values'][op['result']]['cleanup_slot']
    s_src && s_src >= 0 && s_src == s_dst
  end
  need(!coalesced_moves.empty?, 'expected coalesced move operations sharing cleanup_slot')
  need(coalesced_moves.none? { |op| op['attributes'].key?('cleanup_shadow') }, 'coalesced move must elide cleanup_shadow stores')

  # Verify non-unwinding leaf function elided cleanup_frame completely!
  need(fn_leaf['cleanup_frame']['enabled'] == false && fn_leaf['cleanup_frame']['count'] == 0,
       "expected pure non-unwinding leaf to elide cleanup_frame, got: #{fn_leaf['cleanup_frame'].inspect}")

  # 13b: Negative control — forge aliased cleanup_slot on two simultaneously live credits in fn_live2
  forged = JSON.parse(JSON.generate(owned))
  f2 = forged['functions'][2]
  v_slots = f2['values'].select { |v| v['cleanup_slot'] && v['cleanup_slot'] >= 0 && v['representation'] != mir_rep_id('string16') }
  need(v_slots.map { |v| v['cleanup_slot'] }.uniq.length >= 2, 'fn_live2 must assign distinct slots to simultaneously live records')
  target_slot = v_slots.first['cleanup_slot']
  v_slots.each { |v| v['cleanup_slot'] = target_slot }
  forged_path = File.join(OUT, 'forged_aliased_cslot.json')
  forged_ll = File.join(OUT, 'forged_aliased_cslot.ll')
  File.write(forged_path, JSON.generate(forged))
  _, v_err, v_st = Open3.capture3({ 'JYT_ROOT' => ROOT, 'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib') }, DRIVER, 'emit-llvm', forged_path, forged_ll)
  need(!v_st.success? && v_err.include?('verify_aliased_cleanup_slot'),
       "expected JytMirVerify to reject aliased live cleanup slots with verify_aliased_cleanup_slot, got: #{v_err}")

  { seq_coalesced_slots: seq_slots, coalesced_moves: coalesced_moves.length, leaf_elided: true }
end

# ---------------------------------------------------------------------------
# 14. Goose Zero-RC TLS arenas, recursive nil-leaf tree regions, block-range
#     regions, boundary escape promotion, and global-publish escape safety!
# ---------------------------------------------------------------------------
define_case.call('goose_zero_rc_regions_escape_summaries_and_promotion') do
  src_path = File.join(OUT, 'goose_zero_rc_and_escape.jyt')
  bin_path = File.join(OUT, 'goose_zero_rc_and_escape_bin')
  c_out_path = File.join(OUT, 'goose_zero_rc_and_escape.c')
  File.write(src_path, <<~'HEY')
    let g_published = nil

    fn make_tree(d)
      if d == 0
        return {left: nil, right: nil}
      end
      let d2 = d - 1
      return {left: make_tree(d2), right: make_tree(d2)}
    end

    fn check_tree(node)
      if node.left == nil
        return 1
      end
      return 1 + check_tree(node.left) + check_tree(node.right)
    end

    fn publish_and_zero(doc)
      set g_published = doc
      return 0
    end

    program
      # 1. Straight-line dead recursive tree before longlived allocation -> block sub-range Zero-RC region!
      let stretch = check_tree(make_tree(6))
      let longlived = make_tree(5)

      # 2. Loop-body recursive builder -> per-iteration Zero-RC region with 0 release walks!
      let loop_sum = 0
      let i = 0
      while i < 40
        set loop_sum = loop_sum + check_tree(make_tree(5))
        set i = i + 1
      end

      # 3. Mixed loop: live recursive tree interleaved with escaping record promoted before region_exit!
      let summaries = []
      let k = 0
      while k < 10
        let t_live = make_tree(5)
        let rec = {idx: k, score: 63}
        let c = check_tree(t_live)
        set loop_sum = loop_sum + c - 63
        set summaries = push(summaries, rec)
        set k = k + 1
      end

      # 4. Negative escape control: callee publishes parameter to global while returning Int 0!
      let j = 0
      while j < 5
        let tmp_doc = {tag: 'pub-' + to_s(j), val: j * 3}
        _ = publish_and_zero(tmp_doc)
        set j = j + 1
      end

      says stretch
      says loop_sum
      says check_tree(longlived)
      says summaries[9].score
      says g_published.tag + ':' + to_s(g_published.val)
    end
  HEY

  hey_bin = File.join(ROOT, 'bin/jayotee')
  env = { 'JYT_PIPELINE_BIN' => DRIVER, 'JYT_ROOT' => ROOT, 'JYT_RC_ASSERT' => '1', 'JYT_REGION_STATS' => '1' }
  _, build_err, build_st = Open3.capture3(env, hey_bin, 'build', '--keep-ir', src_path, '-o', bin_path)
  need(build_st.success?, "hey build failed on goose_zero_rc_and_escape: #{build_err}")

  ll_text = File.read("#{bin_path}.ll")
  need(ll_text.include?('@jyt_region_mark_zero_rc'), 'expected Zero-RC region to emit @jyt_region_mark_zero_rc in LLVM IR')
  need(ll_text.include?('@jyt_llvm_region_promote_value'), 'expected mixed loop escaping value to emit @jyt_llvm_region_promote_value in LLVM IR')

  out, run_err, run_st = Open3.capture3(env, bin_path)
  need(run_st.success?, "goose_zero_rc_and_escape failed under JYT_RC_ASSERT=1: #{run_err}")
  expected = ["127", (40 * 63).to_s, "63", "63", "pub-4:12"]
  need(out.lines.map(&:chomp) == expected, "unexpected output: #{out.lines.map(&:chomp).inspect} vs #{expected.inspect}")
  need(run_err.include?('outlived=0'), "expected outlived=0 in JYT_REGION_STATS, got: #{run_err.strip}")
  opened_m = run_err[/opened=(\d+)/, 1].to_i
  need(opened_m >= 41, "expected >= 41 Zero-RC regions opened (stretch + 40 loop iters), got opened=#{opened_m} (#{run_err.strip})")

  # Verify JytMirC backend parity on Zero-RC regions and boundary promotion!
  _, c_err, c_st = Open3.capture3(env, DRIVER, 'compile-c', src_path, c_out_path)
  need(c_st.success?, "JytMirC compile-c failed on goose_zero_rc_and_escape: #{c_err}")
  c_text = File.read(c_out_path)
  need(c_text.include?('jyt_region_mark_zero_rc'), 'JytMirC must emit jyt_region_mark_zero_rc')
  need(c_text.include?('jyt_llvm_region_promote_value'), 'JytMirC must emit jyt_llvm_region_promote_value')
  c_obj_path = File.join(OUT, 'goose_zero_rc_and_escape.c.o')
  _, cc_err, cc_st = Open3.capture3('clang', '-std=c11', '-O1', '-Wall', '-Werror', '-c', c_out_path, '-o', c_obj_path)
  need(cc_st.success?, "JytMirC generated C failed clang -std=c11 -Wall -Werror: #{cc_err}")

  { opened: opened_m, outlived: 0, zero_rc_llvm: true, zero_rc_c: true }
end

rows = cases.map do |name, check|
  row = { name: name, passed: false }
  begin
    details = check.call
    row[:details] = details
    row[:passed] = true
  rescue => error
    row[:failure] = "#{error.message} (#{error.backtrace&.first})"
  end
  puts JSON.generate(row)
  $stdout.flush
  row
end

File.write(
  File.join(OUT, 'results.json'),
  JSON.pretty_generate(
    binary_sha256: Digest::SHA256.file(DRIVER).hexdigest,
    scope: 'Native Hey MIR String16, borrows, Perceus reuse, worker dedup, cleanup shadows, and regions',
    cases: rows
  ) + "\n"
)
exit(rows.all? { |r| r[:passed] } ? 0 : 1)
