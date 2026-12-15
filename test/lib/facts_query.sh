# test/lib/facts_query.sh: shell gates ask the typed LLVM-C module probe via test/support/llvm_facts.rb.
#
#   facts_eval TARGET RUBY_EXPR           print the value of a Ruby expression over `facts` (the probed
#                                         module record) and `fn(symbol)` (that functions[] row, or nil);
#                                         a String prints as is, anything else as JSON. Exit 70 if refused.
#   facts_calls TARGET SYMBOL CALLEE      how many times the define SYMBOL calls CALLEE (functions[].calls);
#                                         SYMBOL '*' sums over every define. 0 when absent.
#   facts_decisions TARGET SYMBOL KIND [FORM]
#                                         how many lowering decisions of KIND (and FORM) the define SYMBOL
#                                         carries (functions[].decisions). SYMBOL '*' counts every define.
#   facts_extern TARGET CALLEE            1 when externs[] declares CALLEE, else 0.
#   facts_linkage TARGET SYMBOL           the define's linkage, or the empty string when no define is SYMBOL.
#   facts_require TARGET [LL]             validate only through LlvmFacts.load.

if [ -n "${FACTS_QUERY_ROOT:-}" ]; then :
elif [ -n "${HEY_ROOT:-}" ]; then FACTS_QUERY_ROOT=$HEY_ROOT
elif [ -n "${BASH_SOURCE:-}" ]; then FACTS_QUERY_ROOT=$(CDPATH= cd -- "$(dirname -- "$BASH_SOURCE")/../.." && pwd)
else FACTS_QUERY_ROOT=$(pwd)
fi

facts_eval() {
  fq_target=$1
  fq_expr=$2
  ruby -r "$FACTS_QUERY_ROOT/test/support/llvm_facts.rb" -e '
    target, expr = ARGV
    ir = File.file?(target) && !target.end_with?(".json") ? target : target.sub(/(?:\.ll)?\.facts\.json\z/, ".ll")
    begin
      facts = LlvmFacts.load(ir)
    rescue StandardError => error
      warn "facts_eval: LLVM module probe refused #{ir}: #{error.message}"
      exit 70
    end
    define_method(:fn) { |symbol| facts["functions"].find { |row| row["symbol"] == symbol } }
    value = eval(expr)
    puts(value.is_a?(String) ? value : value.to_json)' "$fq_target" "$fq_expr"
}

facts_calls() {
  facts_eval "$1" "rows = '$2' == '*' ? facts['functions'] : [fn('$2')].compact; rows.sum { |row| row['calls'].fetch('$3', 0) }"
}

facts_decisions() {
  fq_form=${4:-}
  facts_eval "$1" "rows = '$2' == '*' ? facts['functions'] : [fn('$2')].compact; rows.sum { |row| row['decisions'].count { |d| d['kind'] == '$3' && ('$fq_form' == '' || d['form'] == '$fq_form') } }"
}

facts_extern() {
  facts_eval "$1" "facts['externs'].any? { |row| row['symbol'] == '$2' } ? 1 : 0"
}

facts_linkage() {
  facts_eval "$1" "(fn('$2') || {}).fetch('linkage', '')"
}

facts_require() {
  fq_target=$1
  fq_ll=${2:-}
  ruby -r "$FACTS_QUERY_ROOT/test/support/llvm_facts.rb" -e '
    target, ll = ARGV
    ir = !ll.empty? ? ll : (File.file?(target) && !target.end_with?(".json") ? target : target.sub(/(?:\.ll)?\.facts\.json\z/, ".ll"))
    begin
      LlvmFacts.load(ir)
    rescue StandardError => error
      warn "facts_require: LLVM module probe refused #{ir}: #{error.message}"
      exit 70
    end' "$fq_target" "$fq_ll"
}
