#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "The arithmetic cohort requires the configured host OpenSSL headers"
#endif

static int failures;
static size_t credits(HeyValue *box) {
  if (box->kind == HEY_STRING) return hey_sds_refs(hey_str_data(&box->as.str));
  if (box->kind == HEY_BIGINT) return atomic_load(&box->as.bigint_value->refs);
  if (box->kind == HEY_ARRAY) return box->as.array_value->refs;
  return 0;
}
static HeyValue big(void) {
  uint64_t limbs[] = {0,1};
  return hey_big_make(limbs, 2, 0);
}
static void normal(HeyValue *text, HeyValue *wide) {
  HeyValue *left = hey_llvm_int_value(21), *right = hey_llvm_int_value(2);
  HeyValue *(*operations[])(HeyValue *, HeyValue *) = {
    hey_llvm_add_value,hey_llvm_sub_value,hey_llvm_mul_value,hey_llvm_div_value,hey_llvm_mod_value};
  const long expected[] = {23,19,42,10,1};
  for (size_t i=0;i<5;i++) {
    HeyValue *result=operations[i](left,right);
    failures += !result || result->kind!=HEY_INT || result->as.int_value!=expected[i];
    hey_llvm_release_value_ptr(result);
  }
  size_t before=credits(text);
  HeyValue *repeated=hey_llvm_mul_value(text,right);
  size_t n=hey_string_value_length(text);
  failures += repeated->kind!=HEY_STRING || hey_string_value_length(repeated)!=2*n ||
    memcmp(hey_string_value_data(repeated),hey_string_value_data(text),n) ||
    memcmp(hey_string_value_data(repeated)+n,hey_string_value_data(text),n) || credits(text)!=before;
  hey_llvm_release_value_ptr(repeated);
  HeyValue joined=hey_add(hey_value_clone(*text),hey_value_clone(*text));
  failures += joined.kind!=HEY_STRING || hey_string_value_length(&joined)!=2*n || credits(text)!=before;
  hey_value_release(joined);
  HeyValue *product=hey_llvm_mul_value(wide,right);
  failures += product->kind!=HEY_BIGINT || product->as.bigint_value->size!=2 ||
    product->as.bigint_value->limbs[0]!=0 || product->as.bigint_value->limbs[1]!=2 || credits(wide)!=1;
  hey_llvm_release_value_ptr(product);hey_llvm_release_value_ptr(left);hey_llvm_release_value_ptr(right);
  printf("normal-cells=%s\n",failures?"FAIL":"PASS");
}
static void failure(const char *name, HeyValue *left, HeyValue *right,
                    HeyValue *(*borrowed)(HeyValue *, HeyValue *),
                    HeyValue (*consuming)(HeyValue, HeyValue)) {
  size_t l = credits(left), r = credits(right);
  HeyValue a = hey_nil(), b = hey_nil();
  if (consuming) { a = hey_value_clone(*left); b = hey_value_clone(*right); }
  HeyFrameCleanup *before = hey_thread_errors.frames;
  volatile int returned = 0;
  HeyRuntimeRecovery recovery;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    if (borrowed) {
      HeyValue *result = borrowed(left, right); hey_llvm_release_value_ptr(result);
    } else { HeyValue result = consuming(a,b); hey_value_release(result); }
    returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  int ok = !returned && l == credits(left) && r == credits(right) &&
    hey_runtime_last_failure_kind() == HEY_FAILURE_ARITHMETIC &&
    hey_thread_errors.count == 1 && hey_thread_errors.frames == before;
  printf("%s=%s credits=%zu/%zu->%zu/%zu reason=%d count=%d\n", name, ok?"PASS":"FAIL",l,r,credits(left),credits(right),hey_runtime_last_failure_kind(),hey_thread_errors.count);
  failures += !ok;
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue *text = hey_llvm_box_value(hey_string("long borrowed String owner"));
  HeyValue *floating = hey_llvm_box_value(hey_float(1.5));
  HeyValue *zero = hey_llvm_int_value(0);
  HeyValue *wide = hey_llvm_box_value(big());
  HeyValue *array = hey_llvm_box_value(hey_json_empty_array());
  HeyValue *nil = hey_llvm_nil_value();
  normal(text,wide);
  failure("borrow-multiply",text,floating,hey_llvm_mul_value,NULL);
  failure("borrow-subtract",text,floating,hey_llvm_sub_value,NULL);
  failure("borrow-divide",text,floating,hey_llvm_div_value,NULL);
  failure("borrow-modulo",text,floating,hey_llvm_mod_value,NULL);
  failure("borrow-add",nil,array,hey_llvm_add_value,NULL);
  failure("alias-multiply",text,text,hey_llvm_mul_value,NULL);
  failure("big-divide-zero",wide,zero,hey_llvm_div_value,NULL);
  failure("big-modulo-zero",wide,zero,hey_llvm_mod_value,NULL);
  failure("consume-multiply",text,floating,NULL,hey_mul);
  failure("consume-subtract",text,floating,NULL,hey_sub);
  failure("consume-divide",text,floating,NULL,hey_div_op);
  failure("consume-modulo",text,floating,NULL,hey_mod);
  failure("consume-add",nil,array,NULL,hey_add);
  failure("consume-big-divide",wide,zero,NULL,hey_int_div_any);
  failure("consume-big-modulo",wide,zero,NULL,hey_int_mod_any);
  /* Deliberately malformed C ingress: cloning the second Float must refuse
   * nonfinite data after the first long String clone has succeeded. */
  HeyValue invalid = hey_nil(); invalid.kind=HEY_FLOAT; invalid.as.float_value=NAN;
  HeyValue *poison=hey_llvm_box_value(invalid);
  failure("second-clone",text,poison,hey_llvm_mul_value,NULL);
  hey_llvm_release_value_ptr(poison);
  /* Count-and-return is a separate native probe contract: keep the existing
   * logical Nil answer and one reason, without abandoning a recovery frame. */
  size_t before = credits(text);
  HeyFrameCleanup *frame_before = hey_thread_errors.frames;
  hey_runtime_error_silence_push(); hey_runtime_set_count_errors(1);
  HeyValue *answer = hey_llvm_mul_value(text,floating);
  int counted = answer && answer->kind==HEY_NIL && credits(text)==before &&
    hey_thread_errors.frames==frame_before && hey_thread_errors.count==1 &&
    hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC;
  failures += !counted;
  printf("count-return=%s\n",counted?"PASS":"FAIL");
  hey_llvm_release_value_ptr(answer);
  hey_runtime_set_count_errors(0); hey_runtime_error_silence_pop(); hey_runtime_clear_error();
  hey_llvm_release_value_ptr(text); hey_llvm_release_value_ptr(floating);
  hey_llvm_release_value_ptr(zero); hey_llvm_release_value_ptr(wide);
  hey_llvm_release_value_ptr(array); hey_llvm_release_value_ptr(nil);
  hey_runtime_shutdown();
  return failures ? 91 : 0;
}
