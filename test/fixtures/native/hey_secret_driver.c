/* Secret (docket C6), driven by test/gate_secret.sh: it prints and interpolates as [secret], also inside a List;
 * JSON encoding refuses it; == between Secrets compares bytes; == against a plain value and < are refused; reveal
 * gives the value back; and a Secret shared with other threads is retained and released without a race. Each case
 * that must fail runs as its own unit of work. The last line is the pass and failure count. */
#define _POSIX_C_SOURCE 200809L
#include "hey_runtime.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int passes = 0, failures = 0;

#define CHECK(cond, ...) do { if (cond) passes++; else { failures++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static HeyValue secret_text(const char *text) { return hey_secret_new_builtin(hey_string(text)); }

/* Runs fn as a unit of work; returns 1 when it failed with a message containing `needle`. */
typedef void (*CaseFn)(void);
static int fails_with(CaseFn fn, const char *needle) {
  HeyRuntimeRecovery recovery;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    const char *message = hey_runtime_last_error_message();
    int ok = message && strstr(message, needle) != NULL;
    if (!ok) printf("note: message was %s\n", message ? message : "(none)");
    hey_runtime_clear_error();
    return ok;
  }
  fn();
  hey_runtime_recovery_pop(&recovery, 0);
  return 0;
}

static void encode_secret(void) { hey_value_release(hey_json_stringify(secret_text("hunter2"))); }
static void encode_list_with_secret(void) {
  HeyValue list = hey_json_push(hey_json_push(hey_json_empty_array(), hey_string("a")), secret_text("hunter2"));
  hey_value_release(hey_json_stringify(list));
}
static void compare_with_plain(void) { hey_value_release(hey_eq(secret_text("a"), hey_string("a"))); }
static void order_secrets(void) { hey_value_release(hey_lt(secret_text("a"), secret_text("b"))); }
static void reveal_plain(void) { hey_value_release(hey_secret_reveal_builtin(hey_string("x"))); }
static void wrap_int(void) { hey_value_release(hey_secret_new_builtin(hey_int(3))); }

static HeyValue shared;
static void *share_worker(void *arg) {
  (void)arg;
  for (int i = 0; i < 20000; i++) {
    HeyValue copy = hey_value_clone(shared);
    char *text = hey_value_to_owned_cstr(copy);
    if (strcmp(text, "[secret]") != 0) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
    free(text);
    hey_value_release(copy);
  }
  return NULL;
}

int main(void) {
  hey_runtime_init();
  hey_runtime_error_silence_push();
  HeyValue s = secret_text("hunter2");
  char *text = hey_value_to_owned_cstr(s);
  CHECK(strcmp(text, "[secret]") == 0, "to_s gave %s", text);
  free(text);
  HeyValue as_s = hey_to_s_builtin(hey_value_clone(s));
  CHECK(as_s.kind == HEY_STRING && strcmp(as_s.as.str.data, "[secret]") == 0, "to_s builtin");
  hey_value_release(as_s);
  HeyValue list = hey_json_push(hey_json_push(hey_json_empty_array(), hey_string("a")), hey_value_clone(s));
  char *list_text = hey_value_to_owned_cstr(list);
  CHECK(strstr(list_text, "[secret]") && !strstr(list_text, "hunter2"), "a List shows %s", list_text);
  free(list_text);
  hey_value_release(list);
  CHECK(fails_with(encode_secret, "Json.encode refuses a Secret"), "JSON encoding of a Secret must fail");
  CHECK(fails_with(encode_list_with_secret, "Json.encode refuses a Secret"), "JSON encoding of a List holding a Secret must fail");
  CHECK(hey_truthy_release(hey_eq(secret_text("same"), secret_text("same"))), "equal Secrets");
  CHECK(!hey_truthy_release(hey_eq(secret_text("same"), secret_text("samf"))), "different Secrets, same length");
  CHECK(!hey_truthy_release(hey_eq(secret_text("same"), secret_text("same!"))), "different lengths");
  CHECK(!hey_truthy_release(hey_eq(secret_text(""), secret_text("x"))), "empty against one byte");
  CHECK(fails_with(compare_with_plain, "compares only with another Secret"), "== against a plain String must fail");
  CHECK(fails_with(order_secrets, "has no order"), "< on Secrets must fail");
  CHECK(fails_with(reveal_plain, "reveal expects a Secret"), "reveal of a plain value must fail");
  CHECK(fails_with(wrap_int, "expects a String or Bytes"), "a Secret holds only a String or Bytes");
  HeyValue revealed = hey_secret_reveal_builtin(hey_value_clone(s));
  CHECK(revealed.kind == HEY_STRING && revealed.as.str.length == 7 && memcmp(revealed.as.str.data, "hunter2", 7) == 0, "reveal");
  hey_value_release(revealed);
  shared = s;
  pthread_t threads[8];
  for (int i = 0; i < 8; i++) pthread_create(&threads[i], NULL, share_worker, NULL);
  for (int i = 0; i < 8; i++) pthread_join(threads[i], NULL);
  hey_value_release(s);
  printf("%s: %d passed, %d failed\n", failures ? "FAIL" : "ok", passes, failures);
  return failures ? 1 : 0;
}
