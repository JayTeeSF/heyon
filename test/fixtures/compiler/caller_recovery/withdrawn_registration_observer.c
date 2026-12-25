/* Link-time observer for check_caller_recovery's "unregistered" withdrawal.
 *
 * test/support/observer_link.rb retargets the compiled program object's references to
 * hey_frame_cleanup_push/pop onto these two functions (llvm-objcopy --redefine-sym; no IR text is read or
 * edited). The probe's withdrawn run enters gate_path_delta first, so the FIRST registration is that caller's
 * owner frame: it alone is withdrawn (never handed to the runtime), together with every pop of that same
 * frame. Every other registration is forwarded to the real runtime unchanged, so exactly the caller's
 * registration is missing -- the same withdrawal the old .ll edit made, and nothing more.
 *
 * Fail closed: the counts are written to $CALLER_RECOVERY_OBSERVER_LOG at exit, and the gate requires
 * withdrawn_push=1 and withdrawn_pop<=1. An observer that was never reached cannot read as a withdrawal. */
#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>

static HeyFrameCleanup *withdrawn_frame;
static long withdrawn_push, withdrawn_pop, forwarded_push, forwarded_pop;

static void observer_report(void) {
  const char *path = getenv("CALLER_RECOVERY_OBSERVER_LOG");
  if (!path) return;
  FILE *log = fopen(path, "w");
  if (!log) return;
  fprintf(log, "withdrawn_push=%ld withdrawn_pop=%ld forwarded_push=%ld forwarded_pop=%ld\n",
          withdrawn_push, withdrawn_pop, forwarded_push, forwarded_pop);
  fclose(log);
}

void gate_withdrawn_frame_cleanup_push(HeyFrameCleanup *frame, void *const *slots, const char *kinds, long count) {
  if (!withdrawn_frame && withdrawn_push == 0) {
    atexit(observer_report);
    withdrawn_frame = frame;
    withdrawn_push++;
    return;
  }
  forwarded_push++;
  hey_frame_cleanup_push(frame, slots, kinds, count);
}

void gate_withdrawn_frame_cleanup_pop(HeyFrameCleanup *frame) {
  if (frame == withdrawn_frame) {
    withdrawn_pop++;
    return;
  }
  forwarded_pop++;
  hey_frame_cleanup_pop(frame);
}
