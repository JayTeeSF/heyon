#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

# Wrap in the independent hard-timeout path so a capture deadlock fails boundedly instead of wedging a release job.
./bin/heyon tools/hey_timeout.hey \
  30000 \
  ./bin/heyon test specs/language/934_process_dual_pipe_capture.hey \
  | grep -F 'PASS: process argv drains stdout and stderr concurrently' >/dev/null

printf 'process dual-pipe capture regression ok\n'
