/* Shared-box ownership tests for hey_llvm_json_put_key_value_owned_take and
 * hey_llvm_json_reuse_open_take:
 *   insert       inserting a retained payload box clones its value with box_refs=0 and decrements box_refs
 *   overwrite    overwriting a slot with a retained payload box preserves the caller's live box
 *   self_insert  inserting an accumulator box into itself clears cloned.box_refs and decrements box_refs
 *   reuse_open   opening Perceus reuse on a shared record box returns a fresh unshared box */
#include "../../runtime/hey_runtime_bundle.c"

#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...) do { \
  if (!(cond)) { \
    fprintf(stderr, "json_shared_box_owned_put=RED "); \
    fprintf(stderr, __VA_ARGS__); \
    fputc('\n', stderr); \
    failures++; \
  } \
} while (0)

static void check_owned_put(int overwrite) {
  const char *key = "payload";
  HeyValue record = overwrite
    ? hey_json_put_key(hey_json_empty_object(), key, hey_nil())
    : hey_json_empty_object();
  HeyValue *receiver = hey_llvm_box_value(record);
  HeyValue *payload = hey_llvm_box_value(
    hey_json_put_key(hey_json_empty_object(), "answer", hey_int(42)));
  hey_llvm_box_retain(payload);
  receiver = hey_llvm_json_put_key_value_owned_take(receiver, key, payload);

  HeyValue *field = hey_json_find_value(receiver->as.json_value, key);
  CHECK(payload->kind == HEY_JSON && payload->box_refs == 0,
        "case=%s payload kind=%d box_refs=%u",
        overwrite ? "overwrite" : "insert", (int)payload->kind, (unsigned)payload->box_refs);
  CHECK(field != NULL && field->kind == HEY_JSON && field->box_refs == 0,
        "case=%s field=%p box_refs=%u",
        overwrite ? "overwrite" : "insert", (void *)field, field ? (unsigned)field->box_refs : 999U);
  if (payload->kind == HEY_JSON && field && field->kind == HEY_JSON) {
    HeyValue *pa = hey_json_find_value(payload->as.json_value, "answer");
    HeyValue *fa = hey_json_find_value(field->as.json_value, "answer");
    CHECK(pa && pa->as.int_value == 42 && fa && fa->as.int_value == 42,
          "case=%s answer mismatch", overwrite ? "overwrite" : "insert");
  }
  hey_llvm_release_value_ptr(payload);
  hey_llvm_release_value_ptr(receiver);
}

static void check_self_insert(void) {
  HeyValue *acc = hey_llvm_box_value(
    hey_json_put_key(hey_json_empty_object(), "seed", hey_int(7)));
  hey_llvm_box_retain(acc);
  acc = hey_llvm_json_put_key_value_owned_take(acc, "self", acc);
  HeyValue *field = hey_json_find_value(acc->as.json_value, "self");
  CHECK(acc->box_refs == 0, "case=self_insert acc box_refs=%u", (unsigned)acc->box_refs);
  CHECK(field != NULL && field->kind == HEY_JSON && field->box_refs == 0,
        "case=self_insert field box_refs=%u", field ? (unsigned)field->box_refs : 999U);
  hey_llvm_release_value_ptr(acc);
}

static void check_reuse_open_shared(void) {
  HeyValue *rec = hey_llvm_box_value(
    hey_json_put_key(hey_json_empty_object(), "x", hey_int(9)));
  hey_llvm_box_retain(rec);
  HeyValue *opened = hey_llvm_json_reuse_open_take(rec, 1);
  CHECK(opened != rec && opened->box_refs == 0 && rec->box_refs == 0,
        "case=reuse_open opened=%p rec=%p opened_refs=%u rec_refs=%u",
        (void *)opened, (void *)rec, (unsigned)opened->box_refs, (unsigned)rec->box_refs);
  hey_llvm_release_value_ptr(opened);
  hey_llvm_release_value_ptr(rec);
}

int main(void) {
  hey_runtime_init();
  check_owned_put(0);
  check_owned_put(1);
  check_self_insert();
  check_reuse_open_shared();
  hey_runtime_shutdown();
  if (failures) return 1;
  puts("json_shared_box_owned_put=PASS cases=4");
  return 0;
}
