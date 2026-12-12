# Check the canonical AST produced by the native compiler, before HIR.
require 'json'
require 'open3'
require 'fileutils'
require 'digest'

require 'tmpdir'
require_relative 'support/native_hey_driver'

root = File.expand_path('..', __dir__)
parser_only = ENV.key?('PARSER')
pipeline = File.expand_path(parser_only ? ENV.fetch('PARSER') : ENV.fetch('PIPELINE', NativeHeyDriver.pipeline))
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
out = if auto_out
        Dir.mktmpdir('hey-real-ir-parser-')
      else
        dir = File.expand_path(ENV.fetch('OUT'))
        abort 'OUT must be fresh' if File.exist?(dir)
        FileUtils.mkdir_p(dir)
        dir
      end
KIND_BY_ID = {
  1 => 'syntax_tree', 2 => 'diagnostic', 3 => 'module_decl', 4 => 'import_decl',
  5 => 'program_decl', 6 => 'function_decl', 7 => 'actor_decl', 8 => 'worker_decl',
  9 => 'parameter', 10 => 'let_stmt', 11 => 'set_stmt', 12 => 'state_stmt',
  13 => 'return_stmt', 24 => 'if_stmt', 25 => 'while_stmt', 26 => 'until_stmt',
  27 => 'for_stmt', 28 => 'expression_stmt', 29 => 'name_expr', 30 => 'literal_expr',
  31 => 'array_expr', 32 => 'object_entry', 33 => 'object_expr', 34 => 'group_expr',
  35 => 'call_expr', 36 => 'index_expr', 37 => 'member_expr', 38 => 'receiver_call_expr',
  39 => 'prefix_expr', 40 => 'infix_expr', 43 => 'interpolation_expr', 45 => 'spread_expr',
  47 => 'named_argument'
}.freeze
NODE_FIELDS = {
  'syntax_tree' => %w[forms diagnostics token_count],
  'function_decl' => %w[name parameters body type_annotation visibility],
  'parameter' => %w[name type_annotation annotation_type value parameter_kind ownership_mode],
  'let_stmt' => %w[name value type_annotation],
  'return_stmt' => %w[value],
  'if_stmt' => %w[condition then_body else_body],
  'call_expr' => %w[callee arguments],
  'receiver_call_expr' => %w[receiver member arguments],
  'infix_expr' => %w[operator left right]
}.freeze
node_kind = lambda do |node|
  node['kind'] || KIND_BY_ID.fetch(node.fetch('kind_id'))
end
field = lambda do |node, name|
  k = node_kind.call(node)
  fields = NODE_FIELDS.fetch(k)
  index = fields.index(name)
  raise "unknown #{k}.#{name}" unless index
  node.fetch('slots').fetch(index)
end
results = []
at_exit do
  if File.directory?(out)
    File.write(out + '/results.json', JSON.pretty_generate(
      producer: parser_only ? 'canonical native parser' : 'native source admission',
      pipeline_sha256: Digest::SHA256.file(pipeline).hexdigest,
      cases: results, failure: $! && $!.message) + "\n")
  end
  FileUtils.rm_rf(out) if auto_out
end
admit = lambda do |name, source, expected_error = nil|
  path = out + '/' + name
  File.write(path + '.jyt', source)
  args = parser_only ? [pipeline, path + '.jyt', path + '.ast.json'] : [pipeline, 'resolve-source', path + '.jyt', path + '.ast.json']
  stdout, stderr, status = Open3.capture3(*args, chdir: root)
  File.write(path + '.stdout', stdout)
  File.write(path + '.stderr', stderr)
  results << {name: name, exit: status.exitstatus, expected_error: expected_error}
  if expected_error
    raise "#{name}: invalid source was accepted" if status.success?
    raise "#{name}: wrong diagnostic: #{stderr}" unless stderr.include?(expected_error)
    next nil
  end
  raise "#{name}: admission failed: #{stderr}" unless status.success?
  artifact = JSON.parse(File.read(path + '.ast.json'), max_nesting: false)
  parser_only ? artifact : artifact.fetch('snapshot').fetch('parse_artifact').fetch('units')[0].fetch('tree')
end

tree = admit.call('case_boolean_precedence', <<~HEY)
  fn answer(subject)
    case subject
    when false or true
      return 1
    else
      return 2
    end
  end
HEY
function = field.call(tree, 'forms').fetch(0)
body = field.call(function, 'body')
raise 'case subject must have exactly one initializer' unless body.size == 2 && node_kind.call(body[0]) == 'let_stmt'
condition = field.call(body[1], 'condition')
raise 'case arm must compare the subject with the WHOLE arm expression' unless node_kind.call(condition) == 'infix_expr' && field.call(condition, 'operator') == '=='
right = field.call(condition, 'right')
raise 'case arm lost its internal or expression' unless node_kind.call(right) == 'infix_expr' && field.call(right, 'operator') == 'or'
puts 'case_boolean_precedence PASS (source -> AST)'

admit.call('required_keyword_after_optional', "fn f(first: 1, second:)\n  return first\nend\n", 'parameters go in this order:')
puts 'required_keyword_after_optional REJECTED'

tree = admit.call('six_parameter_kinds', "fn f(req, opt = 1, ...rest, required:, optional: 2, ...named)\n  return req\nend\n")
parameters = field.call(field.call(tree, 'forms')[0], 'parameters')
actual = parameters.map { |p| [field.call(p, 'parameter_kind'), !field.call(p, 'value').nil?] }
wanted = [['positional', false], ['positional', true], ['rest', false], ['keyword', false], ['keyword', true], ['keyword_rest', false]]
raise "six parameter kinds changed: #{actual.inspect}" unless actual == wanted
puts 'six_parameter_kinds PASS (source -> AST)'

{
  'for_extra_binder' => ["fn f()\n for x y in [1]\n says x\n end\nend\n", 'for header must be:'],
  'for_non_identifier' => ["fn f()\n for 1 in [1]\n says 1\n end\nend\n", 'for header must be:'],
  'function_extra_token' => ["fn f junk()\n return 1\nend\n", 'function declaration has no binder occurrence'],
  'function_extra_token_without_parens' => ["fn f junk\n return 1\nend\n", 'function declaration has no binder occurrence'],
  'parameter_hole' => ["fn f(a,,b)\n return a\nend\n", 'a parameter is missing']
}.each do |name, (source, message)|
  admit.call(name, source, message)
  puts name + ' REJECTED'
end

tree = admit.call('rooted_argument', "module M\n fn value()\n return 1\n end\nend\nfn identity(x)\n return x\nend\nfn answer()\n return identity(::M.value())\nend\n")
answer = field.call(tree, 'forms').last
call = field.call(field.call(answer, 'body')[0], 'value')
argument = field.call(call, 'arguments')[0]
raise 'rooted positional argument became a named argument' if node_kind.call(argument) == 'named_argument'
raise 'rooted module call was lost' unless node_kind.call(argument) == 'receiver_call_expr'
puts 'rooted_argument PASS (source -> AST)'

tree = admit.call('case_subject_once', <<~HEY)
  fn subject()
    return 1
  end
  fn answer()
    case subject()
    when 1, 2
      return 3
    when 4
      return 5
    else
      return 6
    end
  end
HEY
body = field.call(field.call(tree, 'forms').last, 'body')
raise 'subject call must occur in one binding initializer' unless body.size == 2 && node_kind.call(field.call(body[0], 'value')) == 'call_expr'
condition = field.call(body[1], 'condition')
raise 'multiple arm values must be an or of complete comparisons' unless field.call(condition, 'operator') == 'or' && %w[left right].all? { |side| field.call(field.call(condition, side), 'operator') == '==' }
later = field.call(body[1], 'else_body')
raise 'later arm must remain a nested if' unless later.size == 1 && node_kind.call(later[0]) == 'if_stmt'
puts 'case_subject_once PASS (source -> AST)'
