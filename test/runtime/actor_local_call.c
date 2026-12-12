#include "jyt_runtime.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long total;
static long expired_id;
static JytValue snapshot;
static atomic_int duplicate_rejected;
static JytValue field(JytValue value, const char *key) {
  return jyt_json_get_key(jyt_value_clone(value), key);
}
static void code_is(JytValue result, const char *expected) {
  JytValue code = field(result, "code");
  assert(code.kind == JYT_STRING && !strcmp(jyt_string_value_data(&code), expected));
  jyt_value_release(code);
  jyt_value_release(result);
}
static long step(JytValue *boxed_msg) {
  JytValue message = boxed_msg ? *boxed_msg : jyt_nil();
  JytValue id = field(message, "reply_id");
  JytValue body = field(message, "body");
  if (body.kind == JYT_JSON) {
    jyt_value_release(snapshot);
    snapshot = jyt_value_clone(body);
    jyt_value_release(jyt_actor_reply_value(jyt_value_clone(id), jyt_value_clone(snapshot)));
  } else if (body.kind == JYT_INT && body.as.int_value == -3) {
    snapshot = jyt_json_put_key(snapshot, "n", jyt_int(9));
    jyt_value_release(jyt_actor_reply_value(jyt_value_clone(id), jyt_value_clone(snapshot)));
  } else if (body.kind == JYT_INT && body.as.int_value == -1) {
    expired_id = id.as.int_value;
  } else if (body.kind == JYT_INT && body.as.int_value == -2) {
    JytValue late = jyt_actor_reply_value(jyt_int(expired_id), jyt_int(99));
    assert(late.kind == JYT_BOOL && !late.as.bool_value);
    jyt_value_release(late);
    code_is(jyt_actor_call_value(jyt_int(0), jyt_nil(), jyt_int(100)), "actor_call_from_actor");
    jyt_value_release(jyt_actor_reply_value(jyt_value_clone(id), jyt_int(total)));
  } else {
    total += body.as.int_value;
    JytValue reply = jyt_actor_reply_value(jyt_value_clone(id), jyt_int(total));
    assert(reply.kind == JYT_BOOL && reply.as.bool_value);
    jyt_value_release(reply);
    JytValue duplicate = jyt_actor_reply_value(jyt_value_clone(id), jyt_int(-999));
    assert(duplicate.kind == JYT_BOOL && !duplicate.as.bool_value);
    atomic_fetch_add(&duplicate_rejected, 1);
    jyt_value_release(duplicate);
  }
  jyt_value_release(id);
  jyt_value_release(body);
  jyt_llvm_release_value_ptr(boxed_msg);
  return 1;
}
static JytValue owner;
static void *caller(void *unused) {
  (void)unused;
  JytValue result = jyt_actor_call_value(jyt_value_clone(owner), jyt_int(1), jyt_int(3000));
  code_is(result, "ok");
  return NULL;
}
int main(void) {
  jyt_runtime_init();
  snapshot = jyt_nil();
  JytValue *owner_box = jyt_llvm_actor_spawn_record_values("counter", step, 0, 0, NULL);
  owner = jyt_value_clone(*owner_box);
  jyt_llvm_release_value_ptr(owner_box);
  pthread_t callers[16];
  for (int i=0; i<16; i++) assert(!pthread_create(&callers[i], NULL, caller, NULL));
  for (int i=0; i<16; i++) pthread_join(callers[i], NULL);
  code_is(jyt_actor_call_value(jyt_value_clone(owner), jyt_int(-1), jyt_int(10)), "actor_call_timeout");
  JytValue result = jyt_actor_call_value(jyt_value_clone(owner), jyt_int(-2), jyt_int(1000));
  JytValue value = field(result, "value");
  assert(value.kind == JYT_INT && value.as.int_value == 16);
  jyt_value_release(value);
  code_is(result, "ok");
  assert(atomic_load(&duplicate_rejected) == 16);
  JytValue original = jyt_json_put_key(jyt_json_empty_object(), "n", jyt_int(1));
  JytValue first = jyt_actor_call_value(jyt_value_clone(owner), jyt_value_clone(original), jyt_int(1000));
  JytValue changed = jyt_actor_call_value(jyt_value_clone(owner), jyt_int(-3), jyt_int(1000));
  JytValue first_value = field(first, "value");
  JytValue changed_value = field(changed, "value");
  JytValue old_n = field(first_value, "n");
  JytValue new_n = field(changed_value, "n");
  JytValue source_n = field(original, "n");
  assert(old_n.as.int_value == 1 && source_n.as.int_value == 1 && new_n.as.int_value == 9);
  jyt_value_release(old_n); jyt_value_release(new_n); jyt_value_release(source_n);
  jyt_value_release(first_value); jyt_value_release(changed_value);
  jyt_value_release(first); jyt_value_release(changed); jyt_value_release(original);
  code_is(jyt_actor_call_value(jyt_int(0), jyt_nil(), jyt_int(10)), "actor_unavailable");
  code_is(jyt_actor_call_value(jyt_value_clone(owner), jyt_nil(), jyt_int(0)), "invalid_timeout");
  jyt_actor_stop_value(jyt_value_clone(owner));
  jyt_actor_join_value(jyt_value_clone(owner));
  code_is(jyt_actor_call_value(jyt_value_clone(owner), jyt_nil(), jyt_int(10)), "actor_unavailable");
  jyt_value_release(owner);
  jyt_value_release(snapshot);
  jyt_runtime_shutdown();
  puts("PASS concurrent local calls, state, timeout, late/duplicate replies, actor wait rejection, stopped target");
}
