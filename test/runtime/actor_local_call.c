#include "hey_runtime.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long total;
static long expired_id;
static HeyValue snapshot;
static atomic_int duplicate_rejected;
static HeyValue field(HeyValue value, const char *key) {
  return hey_json_get_key(hey_value_clone(value), key);
}
static void code_is(HeyValue result, const char *expected) {
  HeyValue code = field(result, "code");
  assert(code.kind == HEY_STRING && !strcmp(hey_string_value_data(&code), expected));
  hey_value_release(code);
  hey_value_release(result);
}
static long step(HeyValue *boxed_msg) {
  HeyValue message = boxed_msg ? *boxed_msg : hey_nil();
  HeyValue id = field(message, "reply_id");
  HeyValue body = field(message, "body");
  if (body.kind == HEY_JSON) {
    hey_value_release(snapshot);
    snapshot = hey_value_clone(body);
    hey_value_release(hey_actor_reply_value(hey_value_clone(id), hey_value_clone(snapshot)));
  } else if (body.kind == HEY_INT && body.as.int_value == -3) {
    snapshot = hey_json_put_key(snapshot, "n", hey_int(9));
    hey_value_release(hey_actor_reply_value(hey_value_clone(id), hey_value_clone(snapshot)));
  } else if (body.kind == HEY_INT && body.as.int_value == -1) {
    expired_id = id.as.int_value;
  } else if (body.kind == HEY_INT && body.as.int_value == -2) {
    HeyValue late = hey_actor_reply_value(hey_int(expired_id), hey_int(99));
    assert(late.kind == HEY_BOOL && !late.as.bool_value);
    hey_value_release(late);
    code_is(hey_actor_call_value(hey_int(0), hey_nil(), hey_int(100)), "actor_call_from_actor");
    hey_value_release(hey_actor_reply_value(hey_value_clone(id), hey_int(total)));
  } else {
    total += body.as.int_value;
    HeyValue reply = hey_actor_reply_value(hey_value_clone(id), hey_int(total));
    assert(reply.kind == HEY_BOOL && reply.as.bool_value);
    hey_value_release(reply);
    HeyValue duplicate = hey_actor_reply_value(hey_value_clone(id), hey_int(-999));
    assert(duplicate.kind == HEY_BOOL && !duplicate.as.bool_value);
    atomic_fetch_add(&duplicate_rejected, 1);
    hey_value_release(duplicate);
  }
  hey_value_release(id);
  hey_value_release(body);
  hey_llvm_release_value_ptr(boxed_msg);
  return 1;
}
static HeyValue owner;
static void *caller(void *unused) {
  (void)unused;
  HeyValue result = hey_actor_call_value(hey_value_clone(owner), hey_int(1), hey_int(3000));
  code_is(result, "ok");
  return NULL;
}
int main(void) {
  hey_runtime_init();
  snapshot = hey_nil();
  HeyValue *owner_box = hey_llvm_actor_spawn_record_values("counter", step, 0, 0, NULL);
  owner = hey_value_clone(*owner_box);
  hey_llvm_release_value_ptr(owner_box);
  pthread_t callers[16];
  for (int i=0; i<16; i++) assert(!pthread_create(&callers[i], NULL, caller, NULL));
  for (int i=0; i<16; i++) pthread_join(callers[i], NULL);
  code_is(hey_actor_call_value(hey_value_clone(owner), hey_int(-1), hey_int(10)), "actor_call_timeout");
  HeyValue result = hey_actor_call_value(hey_value_clone(owner), hey_int(-2), hey_int(1000));
  HeyValue value = field(result, "value");
  assert(value.kind == HEY_INT && value.as.int_value == 16);
  hey_value_release(value);
  code_is(result, "ok");
  assert(atomic_load(&duplicate_rejected) == 16);
  HeyValue original = hey_json_put_key(hey_json_empty_object(), "n", hey_int(1));
  HeyValue first = hey_actor_call_value(hey_value_clone(owner), hey_value_clone(original), hey_int(1000));
  HeyValue changed = hey_actor_call_value(hey_value_clone(owner), hey_int(-3), hey_int(1000));
  HeyValue first_value = field(first, "value");
  HeyValue changed_value = field(changed, "value");
  HeyValue old_n = field(first_value, "n");
  HeyValue new_n = field(changed_value, "n");
  HeyValue source_n = field(original, "n");
  assert(old_n.as.int_value == 1 && source_n.as.int_value == 1 && new_n.as.int_value == 9);
  hey_value_release(old_n); hey_value_release(new_n); hey_value_release(source_n);
  hey_value_release(first_value); hey_value_release(changed_value);
  hey_value_release(first); hey_value_release(changed); hey_value_release(original);
  code_is(hey_actor_call_value(hey_int(0), hey_nil(), hey_int(10)), "actor_unavailable");
  code_is(hey_actor_call_value(hey_value_clone(owner), hey_nil(), hey_int(0)), "invalid_timeout");
  hey_actor_stop_value(hey_value_clone(owner));
  hey_actor_join_value(hey_value_clone(owner));
  code_is(hey_actor_call_value(hey_value_clone(owner), hey_nil(), hey_int(10)), "actor_unavailable");
  hey_value_release(owner);
  hey_value_release(snapshot);
  hey_runtime_shutdown();
  puts("PASS concurrent local calls, state, timeout, late/duplicate replies, actor wait rejection, stopped target");
}
