#!/bin/sh
# One manifest projected to four consumers: this gate fails closed on drift AND on a consumer that stopped reading the projection.
set -e
cd "$(dirname "$0")/.."

./build/hey-bootstrap module-closure --verify

# A projection that regenerates cleanly but is never read is the same defect wearing a receipt.
if [ -f runtime/heyc.c ]; then
  grep -Fq '#include "hey_compiled_in_modules.inc"' runtime/heyc.c
fi

# Retired parser/verifier modules must never reappear in the compiled-in closure.
test ! -e stdlib/HeyParser.hey
test ! -e stdlib/HeyVerify.hey

# Every declared module must name a real source, and must declare a reason.
missing=0
ruby - <<'RUBY' || missing=1
require 'json'
manifest = JSON.parse(File.read('compiler/generated/module_closure_manifest.json'))
bad = false
required = %w[JytProgramResolution JytSyntaxTree JytNames JytTokens JytMirVerify JytMirLlvm]
retired = %w[HeyParser HeySymbols HeySyntax HeyVerify]
present = manifest.fetch('compiled_in').map { |row| row.fetch('module') }
missing_required = (required - present).sort
unless missing_required.empty?
  warn 'compiler modules missing compiled-in authority: ' + missing_required.join(', ')
  bad = true
end
lingering_retired = (retired & present).sort
unless lingering_retired.empty?
  warn 'retired compiler modules still present in compiled-in closure: ' + lingering_retired.join(', ')
  bad = true
end
manifest.fetch('compiled_in').each do |row|
  unless File.file?(row.fetch('source'))
    warn 'manifest names a missing source: ' + row.fetch('source')
    bad = true
  end
  if row.fetch('reason').empty?
    warn row.fetch('module') + ' declares no hey-module-abi-reason'
    bad = true
  end
end
exit(bad ? 1 : 0)
RUBY
[ "$missing" -eq 0 ]

echo 'module_closure_manifest=ok'
