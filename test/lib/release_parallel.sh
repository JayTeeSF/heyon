# Bounded parallel helpers; source this only AFTER ROOT is set.
: "${JYT_BACKEND_WORLD_JOBS:=8}"
: "${JYT_RELEASE_JOBS:=$JYT_BACKEND_WORLD_JOBS}"
export JYT_BACKEND_WORLD_JOBS JYT_RELEASE_JOBS

release_jobs_valid() {
  case "$JYT_RELEASE_JOBS" in ''|*[!0-9]*) echo "JYT_RELEASE_JOBS must be a positive integer" >&2; exit 2 ;; esac
  [ "$JYT_RELEASE_JOBS" -gt 0 ] || { echo "JYT_RELEASE_JOBS must be a positive integer" >&2; exit 2; }
}

release_parallel_dir_for() {
  label="$1"
  safe=$(printf '%s' "$label" | tr ' /:' '___' | tr -cd 'A-Za-z0-9_.-')
  printf '%s/build/release-parallel/%s' "$ROOT" "$safe"
}

release_parallel_print_failed_logs() {
  label="$1"
  base="$2"
  echo "release_parallel failed label=$label jobs=$JYT_RELEASE_JOBS; logs under $base" >&2
  for log in "$base"/*.log; do
    [ -f "$log" ] || continue
    echo "--- $log ---" >&2
    cat "$log" >&2
  done
}

release_parallel_wait_batch() {
  label="$1"
  base="$2"
  pids="$3"
  status=0
  for pid in $pids; do
    if ! wait "$pid"; then
      status=1
    fi
  done
  if [ "$status" -ne 0 ]; then
    release_parallel_print_failed_logs "$label" "$base"
    exit 1
  fi
}

release_parallel() {
  label="$1"
  release_jobs_valid
  base="$(release_parallel_dir_for "$label")"
  rm -rf "$base"
  mkdir -p "$base"
  raw="$base/commands.raw"
  work="$base/commands.work"
  cat >"$raw"
  awk 'NF && $0 !~ /^[[:space:]]*#/' "$raw" >"$work"
  total=$(wc -l <"$work" | tr -d ' ')
  [ "$total" -gt 0 ] || return 0
  printf 'release_parallel label=%s jobs=%s commands=%s log_dir=%s\n' "$label" "$JYT_RELEASE_JOBS" "$total" "$base"

  cmd_dir="$base/cmds"
  mkdir -p "$cmd_dir"
  i=0
  : >"$base/cmds.list"
  while IFS= read -r cmd; do
    i=$((i + 1))
    cmd_file="$cmd_dir/$(printf '%06d' "$i").sh"
    printf '%s\n' "$cmd" >"$cmd_file"
    printf '%s\n' "$cmd_file" >>"$base/cmds.list"
  done <"$work"

  if [ "$JYT_RELEASE_JOBS" -le 1 ] || [ "$total" -le 1 ]; then
    for cmd_file in "$cmd_dir"/*.sh; do
      [ -f "$cmd_file" ] || continue
      idx=$(basename "$cmd_file" .sh)
      log="$base/$idx.log"
      printf '+ %s\n' "$(cat "$cmd_file")" >"$log"
      sh "$cmd_file" >>"$log" 2>&1 || { cat "$log" >&2; exit 1; }
    done
    printf 'release_parallel ok label=%s commands=%s log_dir=%s\n' "$label" "$total" "$base"
    return 0
  fi

  batch_pids=""
  batch_count=0
  for cmd_file in "$cmd_dir"/*.sh; do
    [ -f "$cmd_file" ] || continue
    idx=$(basename "$cmd_file" .sh)
    log="$base/$idx.log"
    (
      printf '+ %s\n' "$(cat "$cmd_file")" >"$log"
      sh "$cmd_file" >>"$log" 2>&1
    ) &
    pid=$!
    batch_pids="$batch_pids $pid"
    batch_count=$((batch_count + 1))
    if [ "$batch_count" -ge "$JYT_RELEASE_JOBS" ]; then
      release_parallel_wait_batch "$label" "$base" "$batch_pids"
      batch_pids=""
      batch_count=0
    fi
  done
  if [ "$batch_count" -gt 0 ]; then
    release_parallel_wait_batch "$label" "$base" "$batch_pids"
  fi
  printf 'release_parallel ok label=%s commands=%s log_dir=%s\n' "$label" "$total" "$base"
}

release_parallel_capped() {
  label="$1"
  cap="$2"
  shift 2
  release_jobs_valid
  case "$cap" in ''|*[!0-9]*) echo "release_parallel_capped cap must be a positive integer" >&2; exit 2 ;; esac
  [ "$cap" -gt 0 ] || { echo "release_parallel_capped cap must be a positive integer" >&2; exit 2; }
  old_jobs="$JYT_RELEASE_JOBS"
  if [ "$JYT_RELEASE_JOBS" -gt "$cap" ]; then
    JYT_RELEASE_JOBS="$cap"
    export JYT_RELEASE_JOBS
  fi
  release_parallel "$label" "$@"
  JYT_RELEASE_JOBS="$old_jobs"
  export JYT_RELEASE_JOBS
}

release_make_parallel() {
  label="$1"; shift
  release_jobs_valid
  printf 'release_make_parallel label=%s jobs=%s targets=%s\n' "$label" "$JYT_RELEASE_JOBS" "$*"
  make -j "$JYT_RELEASE_JOBS" "$@"
}
