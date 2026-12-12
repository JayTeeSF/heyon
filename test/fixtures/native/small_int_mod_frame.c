#include "../../../runtime/jyt_runtime_bundle.c"
static int failed;
static void expect(int ok,const char *reason){if(!ok){fprintf(stderr,"mod: %s\n",reason);failed=1;}}
static void check(long a,long b,long answer){JytValue r=jyt_mod(jyt_int(a),jyt_int(b));expect(r.kind==JYT_INT&&r.as.int_value==answer,"SmallInt answer changed");jyt_value_release(r);}
static void zero(int boxed,int counted){
  JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;
  jyt_runtime_error_silence_push();
  if(counted){hey_runtime_set_count_errors(1);JytValue r=jyt_mod(jyt_int(7),jyt_int(0));expect(r.kind==JYT_INT&&r.as.int_value==0,"counted zero answer changed");jyt_value_release(r);}
  else {JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
    if(boxed){JytValue *a=jyt_llvm_int_value(7),*b=jyt_llvm_int_value(0);void *slots[]={&a,&b};JytFrameCleanup caller;jyt_frame_cleanup_push(&caller,slots,"vv",2);JytValue *r=jyt_llvm_mod_value(a,b);jyt_llvm_release_value_ptr(r);jyt_llvm_release_value_ptr(a);a=NULL;jyt_llvm_release_value_ptr(b);b=NULL;jyt_frame_cleanup_pop(&caller);}
    else{JytValue r=jyt_mod(jyt_int(7),jyt_int(0));jyt_value_release(r);}returned=1;
  }jyt_runtime_recovery_pop(&recovery,returned?0:1);expect(!returned,"zero division continued");}
  expect(jyt_thread_errors.frames==before&&jyt_thread_errors.count==1&&jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC,"zero first reason/frame changed");
  expect(strstr(jyt_runtime_last_error_message(),"% by zero")!=NULL,"zero message changed");
  if(counted)hey_runtime_set_count_errors(0);jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
 jyt_runtime_init();check(7,3,1);check(-7,3,-1);check(7,-3,1);check(-7,-3,-1);check(0,7,0);check(LONG_MIN,-1,0);check(LONG_MAX,-1,0);check(LONG_MIN,3,LONG_MIN%3);check(LONG_MAX,3,LONG_MAX%3);
 zero(0,0);zero(1,0);zero(0,1);
 uint64_t limbs[]={0,1};JytValue big=jyt_big_make(limbs,2,0);size_t refs=atomic_load(&big.as.bigint_value->refs);JytValue r=jyt_mod(jyt_value_clone(big),jyt_int(3));expect(r.kind==JYT_INT&&r.as.int_value==1&&atomic_load(&big.as.bigint_value->refs)==refs,"BigInt promotion/owner changed");jyt_value_release(r);jyt_value_release(big);
 JytValue *box=jyt_llvm_int_value(3);jyt_llvm_release_value_ptr(box);jyt_runtime_shutdown();puts(failed?"small Int mod FAIL":"small Int mod PASS");return failed?91:0;
}
