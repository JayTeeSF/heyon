# time_rss.sh: the one peak-RSS reading for shell gates and tools (sourced). Native bootstrap uses
# bootstrap.c --rusage directly. Darwin's BSD /usr/bin/time -l reports "N  maximum resident set size" in
# bytes; GNU /usr/bin/time -v reports "Maximum resident set size (kbytes): N" in KiB, converted here to bytes.

# hey_time_flag: the /usr/bin/time flag for the platform's resource report (-l BSD, -v GNU), for a command
# prefix that cannot call a shell function (timeout, env).
hey_time_flag() {
  if [ "$(uname -s)" = Darwin ]; then printf '%s\n' -l; else printf '%s\n' -v; fi
}

# hey_time_run CMD...: run CMD with the platform's resource report on stderr, keeping CMD's exit status.
hey_time_run() {
  /usr/bin/time "$(hey_time_flag)" "$@"
}

# hey_max_rss_bytes [FILE]: the peak resident set size in bytes from a hey_time_run report (FILE, or stdin).
# Prints nothing and exits 1 when the report has no peak line: not measured is not zero.
hey_max_rss_bytes() {
  awk '/^[[:space:]]*[0-9]+[[:space:]]+maximum resident set size[[:space:]]*$/ { print $1; found = 1; exit }
       /Maximum resident set size \(kbytes\):/ { printf "%.0f\n", $NF * 1024; found = 1; exit }
       END { if (!found) exit 1 }' "$@"
}
