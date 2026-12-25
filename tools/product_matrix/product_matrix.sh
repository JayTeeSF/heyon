#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"
exec "$ROOT/bin/heyon" "$ROOT/tools/product_matrix/hey_product_matrix.hey" "$@"
