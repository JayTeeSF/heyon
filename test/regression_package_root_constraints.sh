#!/usr/bin/env sh
# Package resolution honours every project root before choosing a transitive release, and a parent keeps its graph ordinal while child insertion updates the graph. Builds the pure-Hey package driver through ./bin/jayotee build.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-package-root-constraints
rm -rf "$OUT"
mkdir -p "$OUT"
cat > "$OUT/driver.jyt" <<'HEY'
import 'stdlib:Cli'
import 'stdlib:Json'
import 'stdlib:Packages'
import 'stdlib:Process'

program
  let result = Packages.command(Cli.args())
  says Json.encode_canonical(result)
  if !result.ok
    Process.exit(70)
  end
end
HEY
./bin/jayotee build "$OUT/driver.jyt" -o "$OUT/driver" > "$OUT/build.log" 2>&1 || {
  echo "regression_package_root_constraints: driver build failed" >&2
  tail -20 "$OUT/build.log" >&2
  exit 1
}
ruby test/regression_package_root_constraints.rb "$OUT/driver" "$OUT/work"
