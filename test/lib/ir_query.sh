# test/lib/ir_query.sh: shell gates ask the compiler's typed decoder about HIR/MIR, never the text.
#
# Every function decodes DUMP through tools/hey_ir_query.jyt (JytHir.read_module / JytMir.read_module,
# which verify it) and decides on the returned records as JSON data. A dump the compiler refuses makes
# the helper fail, so no answer is ever given from unverified bytes.
#
#   ir_records DUMP [--function NAME] [--kind KIND]    print the matching records (canonical JSON array);
#                                                      one row per record: function, path, kind, and the
#                                                      record's fields, a nested record as a {kind, path} stub
#   ir_count DUMP RUBY_PREDICATE [--function NAME] [--kind KIND]
#                                                      print how many records satisfy the predicate,
#                                                      a Ruby expression over the record hash `r`
#   ir_eval DUMP RUBY_EXPR [--function NAME] [--kind KIND]
#                                                      print the value of a Ruby expression over `rows`
#                                                      (the matching records). Helpers: at(path) is the row
#                                                      at that path; children(row, field) are the rows of
#                                                      the records directly under row.<field>; parent(row)
#                                                      is the nearest enclosing record row
#   ir_mutate DUMP SPEC_JSON OUT                       write a typed mutant (see tools/hey_ir_query.jyt)
#
# The tool runs compiled, through test/support/jyt_ir_query.sh (the launcher, `hey FILE ARGS`).
# IR_QUERY_INTERP remains only for callers that still name it themselves.
# The repo root: JYT_ROOT when the gate exported it (they all cd there), else this file's grandparent under bash,
# else the current directory (sh gates source this after cd "$ROOT").
if [ -n "${IR_QUERY_ROOT:-}" ]; then :
elif [ -n "${JYT_ROOT:-}" ]; then IR_QUERY_ROOT=$JYT_ROOT
elif [ -n "${BASH_SOURCE:-}" ]; then IR_QUERY_ROOT=$(CDPATH= cd -- "$(dirname -- "$BASH_SOURCE")/../.." && pwd)
else IR_QUERY_ROOT=$(pwd)
fi
IR_QUERY_INTERP=${HEY_RUN:-$IR_QUERY_ROOT/build/jayotee}
IR_QUERY_TOOL=$IR_QUERY_ROOT/test/support/jyt_ir_query.sh

ir_records() {
  "$IR_QUERY_TOOL" records "$@"
}

ir_count() {
  ir_dump=$1
  ir_predicate=$2
  shift 2
  ir_rows=$(ir_records "$ir_dump" "$@") || { echo "ir_count: the compiler's decoder refused $ir_dump" >&2; return 70; }
  printf '%s' "$ir_rows" | ruby -rjson -e 'rows = JSON.parse(STDIN.read); pred = ARGV[0]; puts rows.count { |r| eval(pred) }' "$ir_predicate"
}

ir_eval() {
  ir_dump=$1
  ir_expr=$2
  shift 2
  ir_rows=$(ir_records "$ir_dump" "$@") || { echo "ir_eval: the compiler's decoder refused $ir_dump" >&2; return 70; }
  printf '%s' "$ir_rows" | ruby -rjson -e '
    rows = JSON.parse(STDIN.read)
    by_path = rows.to_h { |row| [row["path"], row] }
    define_method(:at) { |path| by_path[path] }
    define_method(:children) { |row, field| prefix = row["path"] + "." + field + "."; rows.select { |o| o["path"].start_with?(prefix) && !o["path"][prefix.size..].include?(".") } }
    define_method(:parent) { |row| steps = row["path"].split("."); steps.pop; while steps.size > 1; cand = by_path[steps.join(".")]; return cand if cand; steps.pop; end; nil }
    value = eval(ARGV[0])
    puts(value.is_a?(String) ? value : value.to_json)' "$ir_expr"
}

ir_mutate() {
  "$IR_QUERY_TOOL" mutate "$@"
}
