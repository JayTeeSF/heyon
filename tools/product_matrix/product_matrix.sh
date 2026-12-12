#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"
exec "$ROOT/bin/jayotee" "$ROOT/tools/product_matrix/jyt_product_matrix.jyt" "$@"
