#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
OUT="$ROOT/build/regression-pooled-message-slab"
SRC="$OUT/pooled_message_slab.jyt"
APP="$OUT/pooled-message-slab"
mkdir -p "$OUT"
cat > "$SRC" <<'HEY'
spec 'pooled actor message nodes are recycled'
  expect stdout "true\ntrue\ntrue\n"
end

# Message nodes come from per-thread caches that spill to a shared stack, so
# both same-worker traffic (a ping-pong) and cross-thread traffic (the main
# program sending to an actor) reuse nodes instead of allocating one per message.
actor counter
  state count = 0
  receive msg

  if msg == 'hit'
    set count = count + 1
    if count == 3000
      exit
    end
  end
end

actor bouncer
  state partner = nil
  receive msg
  if partner == nil
    set partner = msg
  else
    if msg > 0
      send partner, msg - 1
    else
      if msg == 0
        send partner, -1
      end
      exit
    end
  end
end

program
  let ignored = reset_allocations()
  let a = spawn counter
  let i = 0
  while i < 3000
    send a, 'hit'
    set i = i + 1
  end
  join a
  let left = spawn bouncer
  let right = spawn bouncer
  send left, right
  send right, left
  send left, 3000
  join left
  join right
  let stats = allocations()
  says stats['message_returns'] >= 6000
  says stats['message_reuses'] > stats['message_allocs']
  says stats['message_outstanding'] == 0
end
HEY
# The product always pools actors (formerly `heyc stage0-build --pool-actors`; stage 0 deleted).
"$ROOT/bin/jayotee" build "$SRC" -o "$APP" >/dev/null
# NEVER `wc -l | grep '^N$'`: BSD wc PADS its count, so the anchored pattern can never match on macOS.
test "$("$APP" | grep -x 'true' | wc -l | tr -d ' ')" = 3
echo 'pooled_actor_message_slab_ok=true'
