#!/usr/bin/env sh
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
. "$REPO_ROOT/libexec/htgz-env.sh"

[ -x ./build/heyon ] || { printf '%s\n' 'build/heyon is missing; run make build/heyon' >&2; exit 1; }
./build/heyon test test/known_red/builtins_module_surface_contract.hey
out="$(./build/heyon -e "import 'stdlib:Reflection'
import 'stdlib:Json'
program
  says Json.encode(Reflection.module('stdlib:BuiltIns'))
end")"
ruby -rjson -e '
  builtins = JSON.parse(ARGV.fetch(0))
  abort "BuiltIns is not the default outer exposure" unless builtins.fetch("default_outer_exposure")
  abort "BuiltIns is not concealable" unless builtins.fetch("concealable")
  exposures = builtins.fetch("exposures")
  abort "BuiltIns exposure surface is empty" if exposures.empty?
  len = exposures.find { |entry| entry.fetch("name") == "len" }
  abort "builtin len missing" unless len && len.fetch("forms") == ["unqualified"]
  abort "private or qualified runtime name leaked" if exposures.any? { |entry| entry.fetch("name").include?("__") || entry.fetch("name").include?(".") }
  abort "builtin locations missing" unless exposures.all? { |entry| entry.dig("source_location", "path") == "stdlib/runtime_bindings/HeyPrelude.hey" && entry.dig("source_location", "line").to_i > 0 }
' "$out"
printf '%s\n' 'PASS: stdlib:BuiltIns is one reflectable, concealable default outer exposure surface'
