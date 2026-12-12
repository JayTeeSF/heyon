#!/usr/bin/env sh
# Spec 1196 ONE CLONE PER SEND (LLVM lane): the surface must be `send_pid` -- plain `send` never reaches the defective shim and reads 20 under BOTH shapes -- and array_appends over a 20-element payload is the witness, because send_clones is blind to the redundant clone.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-1196-actor-send-single-clone
rm -rf "$WORK"
mkdir -p "$WORK"

cat > "$WORK/program.jyt" <<'HEY'
actor CloneSink
  receive message
  exit
end

program
  let payload = ['a',2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20]
  let sink = spawn CloneSink
  let target = pid(sink)
  let ignored = reset_allocations()
  let delivered = send_pid(target, payload)
  stop sink
  let stats = allocations()
  says get(stats, 'array_appends')
  says get(stats, 'send_clones')
  says delivered
end
HEY

# Built with the product compiler (formerly heyc build --backend llvm-direct; stage 0 is deleted).
[ -x build/jyt-selfc ] || { echo "regression 1196: FAIL build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }
./bin/jayotee build "$WORK/program.jyt" -o "$WORK/program" >/dev/null
"$WORK/program" > "$WORK/stdout.txt" 2>/dev/null

APPENDS=$(sed -n '1p' "$WORK/stdout.txt")
SEND_CLONES=$(sed -n '2p' "$WORK/stdout.txt")
DELIVERED=$(sed -n '3p' "$WORK/stdout.txt")
echo "regression 1196: array_appends=${APPENDS} send_clones=${SEND_CLONES} delivered=${DELIVERED} for one 20-element send_pid"

# The message must still arrive: a gate that only counted allocations would pass if the send were removed altogether.
if [ "$DELIVERED" != "true" ]; then
  echo "regression 1196: FAIL send_pid did not report delivery" >&2
  exit 1
fi

# 20 appends = exactly one clone of the 20-element payload. Two clones read 40.
if [ "$APPENDS" != "20" ]; then
  echo "regression 1196: FAIL expected 20 array appends for one send of a 20-element array" >&2
  echo "regression 1196: 40 means the send path is cloning the message twice again" >&2
  exit 1
fi

# The blind counter, asserted so its blindness stays demonstrated: 2 either way (send_pid's mailbox clone + the `stop sink` message); if it ever disagrees with array_appends, believe array_appends.
if [ "$SEND_CLONES" != "2" ]; then
  echo "regression 1196: FAIL expected send_clones=2 (mailbox clone + stop message)" >&2
  exit 1
fi

echo 'actor send single clone regression ok'
