#!/usr/bin/env sh
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
. "$REPO_ROOT/libexec/htgz-env.sh"

[ -x build/heyon ] || { echo 'reflection_exposure_forms: RED build/heyon is missing (run make build/heyon)' >&2; exit 1; }
./build/heyon test test/known_red/reflection_module_exposure_forms_contract.hey
out="$(./build/heyon -e "import 'stdlib:Reflection'
import 'stdlib:Json'
program
  says Json.encode(Reflection.module('stdlib:List'))
end")"
ruby -rjson -e '
  list = JSON.parse(ARGV.fetch(0))
  map = list.fetch("exposures").find { |entry| entry.fetch("name") == "map" }
  abort "List.map exposure missing" unless map
  abort "List.map symbol drifted" unless map.fetch("symbol") == "List.map"
  abort "List.map forms drifted" unless map.fetch("forms") == ["qualified", "dotted"]
  abort "List.map location missing" unless map.dig("source_location", "path") == "stdlib/List.hey" && map.dig("source_location", "line").to_i > 0
  abort "private List helper leaked" if list.fetch("exposures").any? { |entry| entry.fetch("name").start_with?("list_") }
' "$out"
printf '%s\n' 'PASS: Reflection.module publishes authoritative stdlib exposure names, forms, symbols, and locations'
