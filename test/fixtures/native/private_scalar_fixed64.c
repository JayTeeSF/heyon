/* Actual runtime implementation; FORCE32 changes only test numeric limits, not
 * host sizeof(long), calling convention, or any production source. It proves
 * canonical promotion on the LLP64 numeric boundary, not Windows execution. */
#include <stdint.h>
#include <limits.h>
#ifdef HEY_TEST_FORCE32_NUMERIC_LIMITS
#undef LONG_MAX
#undef LONG_MIN
#define LONG_MAX INT32_MAX
#define LONG_MIN INT32_MIN
#endif
#include "../../../runtime/hey_runtime_bundle.c"

static void require(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "fixed64: %s\n", message); exit(91); }
}
static void check_int(int64_t input) {
  HeyValue *box = hey_llvm_int_value(input);
  require(box != NULL, "successful Int boxing returned NULL");
  uint64_t magnitude = input < 0 ? UINT64_C(0) - (uint64_t)input : (uint64_t)input;
  if (input >= LONG_MIN && input <= LONG_MAX) {
    require(box->kind == HEY_INT && box->as.int_value == input, "small Int changed");
  } else {
    require(box->kind == HEY_BIGINT, "wide Int did not use canonical promotion");
    HeyBigInt *big = box->as.bigint_value;
    require(big && big->size == 1 && big->limbs[0] == magnitude &&
      (big->negative != 0) == (input < 0), "wide Int magnitude/sign changed");
  }
  /* A retained cell credit is independent of the immutable payload credit. */
  hey_llvm_box_retain(box);
  hey_llvm_release_value_ptr(box);
  hey_llvm_release_value_ptr(box);
}
int main(void) {
  hey_runtime_init();
  const int64_t integers[] = {0,1,-1,INT32_MIN,INT32_MAX,INT64_C(2147483648),
    -INT64_C(2147483649),INT64_C(4294967296),INT64_C(9007199254740993),INT64_MIN,INT64_MAX};
  const int64_t booleans[] = {0,1,2,-1,INT64_C(4294967296),INT64_MIN,INT64_MAX};
  for (size_t n=0;n<sizeof(integers)/sizeof(integers[0]);n++) check_int(integers[n]);
  for (size_t n=0;n<sizeof(booleans)/sizeof(booleans[0]);n++) {
    HeyValue *box = hey_llvm_bool_value(booleans[n]);
    require(box && box->kind == HEY_BOOL && box->as.bool_value == (booleans[n] != 0), "Bool nonzero semantics changed");
    hey_llvm_release_value_ptr(box);
  }
  HeyValue *nil = hey_llvm_nil_value();
  require(nil && nil->kind == HEY_NIL, "logical Nil became physical NULL");
  hey_llvm_release_value_ptr(nil);
  hey_runtime_shutdown();
#ifdef HEY_TEST_FORCE32_NUMERIC_LIMITS
  puts("private scalar fixed64 PASS forced32-numeric-limits (not Windows execution)");
#else
  puts("private scalar fixed64 PASS native-host-limits");
#endif
  return 0;
}
