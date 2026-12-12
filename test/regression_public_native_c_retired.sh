#!/usr/bin/env sh
# OUT is an optional caller input; private scratch names use HEY_. The gate takes no compiler: the product is always
# bin/jayotee under this checkout (argument 1 is ignored; formerly the heyc binary under test -- stage 0 deleted).
set -eu
HEY_CCLI_TEST_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$HEY_CCLI_TEST_ROOT"
HEY_CCLI_TEST_OUTPUT=${OUT:-$HEY_CCLI_TEST_ROOT/build/regression-public-native-c-retired}
ruby "$HEY_CCLI_TEST_ROOT/test/gate_jytc_retired_compiler_routes.rb" product "$HEY_CCLI_TEST_OUTPUT"
printf 'public native-c retired regression ok\n'
