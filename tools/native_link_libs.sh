#!/bin/sh
# Prints the platform libraries a direct native link of the Hey runtime needs (-ldl -lm on Linux, nothing
# elsewhere), from the Makefile's HEY_NATIVE_LOADER_LIBS, the value the product link uses. Use it unquoted:
#   cc ... build/hey_runtime.o ... $(sh "$ROOT/tools/native_link_libs.sh") -o out
cd "$(dirname "$0")/.." && exec make -s --no-print-directory print-native-link-libs
