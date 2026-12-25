#include "../../../runtime/hey_runtime_bundle.c"
static int failed;
static void expect(int ok,const char *reason){if(!ok){fprintf(stderr,"mod: %s\n",reason);failed=1;}}
static void check(long a,long b,long answer){HeyValue r=hey_mod(hey_int(a),hey_int(b));expect(r.kind==HEY_INT&&r.as.int_value==answer,"SmallInt answer changed");hey_value_release(r);}
static void zero(int boxed,int counted){
  HeyFrameCleanup *before=hey_thread_errors.frames;volatile int returned=0;
  hey_runtime_error_silence_push();
  if(counted){hey_runtime_set_count_errors(1);HeyValue r=hey_mod(hey_int(7),hey_int(0));expect(r.kind==HEY_INT&&r.as.int_value==0,"counted zero answer changed");hey_value_release(r);}
  else {HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
    if(boxed){HeyValue *a=hey_llvm_int_value(7),*b=hey_llvm_int_value(0);void *slots[]={&a,&b};HeyFrameCleanup caller;hey_frame_cleanup_push(&caller,slots,"vv",2);HeyValue *r=hey_llvm_mod_value(a,b);hey_llvm_release_value_ptr(r);hey_llvm_release_value_ptr(a);a=NULL;hey_llvm_release_value_ptr(b);b=NULL;hey_frame_cleanup_pop(&caller);}
    else{HeyValue r=hey_mod(hey_int(7),hey_int(0));hey_value_release(r);}returned=1;
  }hey_runtime_recovery_pop(&recovery,returned?0:1);expect(!returned,"zero division continued");}
  expect(hey_thread_errors.frames==before&&hey_thread_errors.count==1&&hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC,"zero first reason/frame changed");
  expect(strstr(hey_runtime_last_error_message(),"% by zero")!=NULL,"zero message changed");
  if(counted)hey_runtime_set_count_errors(0);hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
 hey_runtime_init();check(7,3,1);check(-7,3,-1);check(7,-3,1);check(-7,-3,-1);check(0,7,0);check(LONG_MIN,-1,0);check(LONG_MAX,-1,0);check(LONG_MIN,3,LONG_MIN%3);check(LONG_MAX,3,LONG_MAX%3);
 zero(0,0);zero(1,0);zero(0,1);
 uint64_t limbs[]={0,1};HeyValue big=hey_big_make(limbs,2,0);size_t refs=atomic_load(&big.as.bigint_value->refs);HeyValue r=hey_mod(hey_value_clone(big),hey_int(3));expect(r.kind==HEY_INT&&r.as.int_value==1&&atomic_load(&big.as.bigint_value->refs)==refs,"BigInt promotion/owner changed");hey_value_release(r);hey_value_release(big);
 HeyValue *box=hey_llvm_int_value(3);hey_llvm_release_value_ptr(box);hey_runtime_shutdown();puts(failed?"small Int mod FAIL":"small Int mod PASS");return failed?91:0;
}
