#!/usr/bin/env sh
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BUILD_DIR="$REPO_ROOT/build/restructure-agent60-final-syntax-schema"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh

mkdir -p "$BUILD_DIR"
# The front end is a `hey` launcher: each file is checked with `FRONTEND check FILE` (the product compiler's
# `hey check`). It defaults to the checkout's bin/jayotee; stage 0 (`heyc --check`) is deleted.
if [ "$#" = 2 ] && [ "$1" = '--frontend' ]; then
  FRONTEND="$2"
elif [ "$#" = 0 ]; then
  # A missing product compiler is a failure (never a skip, never an implicit build).
  [ -x "$REPO_ROOT/build/jyt-selfc" ] || { printf '%s\n' 'build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
  FRONTEND="$REPO_ROOT/bin/jayotee"
else
  printf '%s\n' 'usage: regression_agent60_final_syntax_schema.sh [--frontend PATH]' >&2
  exit 2
fi

"$FRONTEND" check compiler/generated/final_syntax/JytFinalSyntaxNodes.jyt
"$FRONTEND" check compiler/generated/final_syntax/JytFinalSyntaxOperators.jyt
"$FRONTEND" check stdlib/JytSyntaxBuffer.jyt
"$FRONTEND" check stdlib/JytSyntaxTree.jyt
"$FRONTEND" check stdlib/JytNames.jyt

ruby <<'RUBY'
abort 'node storage must use slots, not values' if File.read('compiler/generated/final_syntax/JytFinalSyntaxNodes.jyt').include?('node.values')
parser = File.read('stdlib/JytSyntaxTree.jyt', encoding: 'UTF-8')
names = File.read('stdlib/JytNames.jyt', encoding: 'UTF-8')
buffer = File.read('stdlib/JytSyntaxBuffer.jyt', encoding: 'UTF-8')
[
  "import 'stdlib:HeyParser'",
  'read_source_file_into_tokens',
  'make_synthetic_source_text_file',
  'final_syntax_node:'
].each do |needle|
  abort "parser/resolver crossed its token boundary: #{needle}" if (parser + names + buffer).include?(needle)
end
abort 'resolver crossed its token boundary: read_source_text_into_tokens' if (names + buffer).include?('read_source_text_into_tokens')
abort 'parser does not use bounded syntax buffers' unless parser.include?('JytSyntaxBuffer.start') && parser.include?('JytSyntaxBuffer.finish')
abort 'parser constructs non-generated syntax nodes' if parser.match?(/\{\s*kind_id:/)
RUBY

# Keep the parser as source-compiled Hey, never a native facade that reparses.
if grep -REn '"(JytSyntaxTree)\.[a-z_]+"' runtime/ \
  >"$BUILD_DIR/authority-facades.txt"
then
  printf '%s\n' 'a runtime facade exposes the Agent 60 sidecar:' >&2
  cat "$BUILD_DIR/authority-facades.txt" >&2
  exit 1
fi
printf '%s\n' 'parser_source_compiled=no runtime facade'

printf '%s\n' 'PASS: FinalSyntax schema is generated, stable, bounded and drift-checked'
