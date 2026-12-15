/* PER-ACTOR FOOTPRINT CENSUS, in the one unit a text scan cannot fake.
 *
 * WHY A C PROBE AND NOT A GREP. Padding, alignment and the host's
 * pthread_mutex_t / pthread_cond_t sizes are invisible to a scan of the struct
 * declaration -- and on this design the sync pair is most of the record, so a
 * text census would be wrong by more than half. This translation unit includes
 * the runtime itself and prints what the COMPILER computed.
 *
 * THREE UNITS, NAMED, because the published comparisons cross them and at
 * least three drafts of the ledger row have crossed them by accident:
 *
 *   struct bytes   sizeof(HeyActor). Deterministic. This is the unit in which
 *                  "the bare sizeof(HeyActor) struct, 192 bytes, is already
 *                  below Pony's figure" was said, and the same sentence warns
 *                  that it is NOT the unit Pony's ~240 B is quoted in.
 *   malloc bytes   what one spawn actually requests. The record, plus the
 *                  argument block when the actor takes parameters. The name is
 *                  INTERNED (hey_actor_name_intern) and process-lifetime, so it
 *                  is not per-actor and is deliberately not counted here.
 *   RSS slope      (rss_after - rss_before) / actors over a live population.
 *                  This IS the unit of Pony's ~240 B and of Hey's own published
 *                  258 B, and it is the only one of the three that can be
 *                  compared with them. benchmarks/hey/actor_capacity.hey
 *                  measures it; this probe does not.
 *
 * Build-time census only. Never linked into the runtime, the compiler, or any
 * product binary -- it is compiled by test/gate_actor_footprint.sh alone.
 */
#include <stdio.h>
#include <stddef.h>

/* The whole runtime object, as the product links it: hey_runtime.c and the string owner it now shares a unit with. */
#include "hey_runtime_bundle.c"

int main(void) {
  printf("actor_struct_bytes=%zu\n", sizeof(HeyActor));
  /* The pair is no longer IN the record; these report what it WOULD cost, so
   * the saving stays visible and a reintroduction is instantly legible. */
  printf("actor_mutex_bytes=%zu\n", sizeof(pthread_mutex_t));
  printf("actor_cond_bytes=%zu\n", sizeof(pthread_cond_t));
  printf("actor_sync_pair_bytes=%zu\n", sizeof(pthread_mutex_t) + sizeof(pthread_cond_t));
  printf("actor_lock_bytes=%zu\n", sizeof(((HeyActor *)0)->lock));
  printf("park_bucket_bytes=%zu\n", sizeof(HeyParkBucket));
  printf("park_table_total_bytes=%zu\n", sizeof(HeyParkBucket) * HEY_PARK_BUCKETS * 2);
  printf("actor_message_bytes=%zu\n", sizeof(HeyMessage));
  printf("actor_value_bytes=%zu\n", sizeof(HeyValue));

  /* Field offsets, so a growth can be attributed rather than merely noticed. */
  printf("offset_pid=%zu\n", offsetof(HeyActor, pid));
  printf("offset_name_id=%zu\n", offsetof(HeyActor, name_id));
  printf("offset_lock=%zu\n", offsetof(HeyActor, lock));
  printf("offset_head=%zu\n", offsetof(HeyActor, head));
  printf("offset_tail=%zu\n", offsetof(HeyActor, tail));
  printf("offset_exit_reason=%zu\n", offsetof(HeyActor, exit_reason));
  printf("offset_step=%zu\n", offsetof(HeyActor, step));
  printf("offset_arg=%zu\n", offsetof(HeyActor, arg));
  printf("offset_next_actor=%zu\n", offsetof(HeyActor, next_actor));
  printf("offset_inbox=%zu\n", offsetof(HeyActor, inbox));
  printf("offset_scheduled=%zu\n", offsetof(HeyActor, scheduled));
  /* model is a bitfield now, so it has no offsetof. Its presence is what the
   * gate checks structurally; its bit width is what makes the tail pack. */

  /* THE SHARE THE SYNC PAIR TAKES. The published design article names this
   * pair as the next argued slice precisely because of this ratio. */
  /* What the pair WOULD be as a share of the record if it were still inline.
   * Above 100 now, which is the point: the pair is larger than the whole
   * trimmed actor. */
  printf("sync_pair_percent=%zu\n",
         (sizeof(pthread_mutex_t) + sizeof(pthread_cond_t)) * 100 / sizeof(HeyActor));
  return 0;
}
