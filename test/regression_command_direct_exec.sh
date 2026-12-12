#!/usr/bin/env sh
set -eu
mkdir -p build/regression-command
cat > build/regression-command/command_fast_path.jyt <<'HEY'
program
  let direct = command('printf fast')
  if direct['ok'] == false
    fail 'direct command failed'
  end
  if direct['stdout'] != 'fast'
    fail 'direct command stdout mismatch'
  end
  let shell = command('printf shell > build/regression-command/shell.out')
  if shell['ok'] == false
    fail 'shell fallback command failed'
  end
  let readback = command('cat build/regression-command/shell.out')
  if readback['stdout'] != 'shell'
    fail 'shell fallback output mismatch'
  end
  says 'command direct exec ok'
end
HEY
./bin/jayotee build/regression-command/command_fast_path.jyt | grep 'command direct exec ok' >/dev/null
