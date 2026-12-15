#include <stdlib.h>
#include <stdio.h>
static void *comparison_json_buffers[16];static unsigned comparison_json_live,comparison_json_born,comparison_json_dead;
static void comparison_watch(void *p){for(int i=0;i<16;i++)if(!comparison_json_buffers[i]){comparison_json_buffers[i]=p;comparison_json_live++;comparison_json_born++;return;}abort();}
static void comparison_free(void *p){for(int i=0;i<16;i++)if(p&&comparison_json_buffers[i]==p){comparison_json_buffers[i]=NULL;comparison_json_live--;comparison_json_dead++;break;}free(p);}
#define free comparison_free
#include "dynamic_comparisons_runtime.c"
#undef free
#include "dynamic_comparisons_symbols.h"
extern int64_t CALL_EQUAL(HeyValue*,HeyValue*),CALL_NOT_EQUAL(HeyValue*,HeyValue*),CALL_LESS(HeyValue*,HeyValue*),CALL_LESS_EQUAL(HeyValue*,HeyValue*),CALL_GREATER(HeyValue*,HeyValue*),CALL_GREATER_EQUAL(HeyValue*,HeyValue*),CALL_EFFECTS(HeyValue*,HeyValue*),CALL_HELD_FAILURE(HeyValue*,HeyValue*);
extern int64_t CALL_FLOAT(HeyValue*),CALL_INT(HeyValue*),CALL_STRING(HeyValue*),CALL_FIRST_FAILURE(HeyValue*);
static int failed;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"comparison: %s\n",label);failed=1;}}
static void fault(HeyValue *left,HeyValue *right,int mode,const char *message){
  HeyFrameCleanup *frame=hey_thread_errors.frames;unsigned long long s=comparison_sds_born-comparison_sds_dead,b=comparison_big_born-comparison_big_dead;unsigned json=comparison_json_live;
  HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){if(mode==1)(void)CALL_LESS(left,right);else if(mode==2)(void)CALL_FIRST_FAILURE(left);else(void)CALL_HELD_FAILURE(left,right);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"one first error");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"central diagnostic");check(hey_thread_errors.frames==frame,"frame restoration");check(comparison_sds_born-comparison_sds_dead==s,"SDS failure ownership");check(comparison_big_born-comparison_big_dead==b,"BigInt failure ownership");check(comparison_json_live==json,"completed JSON string leaked across right failure");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
  hey_runtime_init();HeyValue big=hey_nil();check(hey_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");
  HeyJsonArray *array=hey_json_array_new();hey_json_array_append_take(array,hey_int(7));HeyJsonObject *map=hey_json_object_new();hey_json_object_set_take(map,"key",hey_string("a long counted owned selected payload"));
  HeyValue values[]={hey_nil(),hey_bool(0),hey_bool(1),hey_int(0),hey_int(9007199254740993LL),big,hey_float(0.0),hey_float(1.0),hey_string_from_range("a\0b",3),hey_string_from_range("a\0c",3),hey_json_array_value_take(array),hey_json_value_take(map)};
  HeyValue secret=hey_secret_new_builtin(hey_string("a long secret whose equality stays constant-time")),same=hey_secret_new_builtin(hey_string("a long secret whose equality stays constant-time"));
  HeyJsonArray *bad_array=hey_json_array_new();hey_json_array_append_take(bad_array,hey_value_clone(secret));HeyValue bad=hey_json_array_value_take(bad_array);
  for(int n=0;n<20;n++){
    for(size_t i=0;i<sizeof values/sizeof values[0];i++)for(size_t k=0;k<sizeof values/sizeof values[0];k++){
      HeyValue *a=&values[i],*b=&values[k];int equal=hey_value_equal_borrowed(*a,*b);unsigned long long clones=comparison_clones;
      check(CALL_EQUAL(a,b)==equal&&CALL_NOT_EQUAL(a,b)==!equal,"generic equality");check(comparison_clones==clones,"borrowed comparison cloned an input");
      int ok=0,cmp=hey_compare_raw(*a,*b,&ok);if(ok){clones=comparison_clones;check(CALL_LESS(a,b)==(cmp<0)&&CALL_LESS_EQUAL(a,b)==(cmp<=0)&&CALL_GREATER(a,b)==(cmp>0)&&CALL_GREATER_EQUAL(a,b)==(cmp>=0),"generic order");check(comparison_clones==clones,"borrowed order cloned an input");}
      HeyValue borrowed=hey_compiler_node_borrow_handle_create(hey_nil(),a);check(CALL_EQUAL(&borrowed,b)==equal,"borrowed compiler view");check(hey_compiler_node_borrow_handle_value(&borrowed)==a,"borrow survives");hey_value_release(borrowed);
    }
    check(CALL_EQUAL(&secret,&same)==1&&CALL_NOT_EQUAL(&secret,&same)==0,"Secret equality owner");
    check(CALL_FLOAT(&values[7])==1&&CALL_FLOAT(&values[8])==0,"mixed Value Float equality");check(CALL_INT(&values[4])==1&&CALL_INT(&values[5])==0,"mixed Value unbounded Int order");check(CALL_STRING(&values[8])==1&&CALL_STRING(&values[9])==0,"mixed counted String equality");
    HeyValue stale=hey_compiler_node_borrow_handle_create(hey_nil(),&values[8]);hey_value_release(stale);check(CALL_EQUAL(&stale,&values[0])==1,"stale borrowed view is Nil");
    fault(&values[10],&bad,0,"refuses a Secret");fault(&secret,&values[0],0,"compares only with another Secret");fault(&secret,&same,1,"has no order");fault(&values[0],&values[1],1,"comparison expects");
  }
  check(CALL_EFFECTS(&values[8],&values[8])==1,"once effect result");fault(&values[0],&values[0],2,"arithmetic: / by zero");
  hey_value_release(bad);hey_value_release(secret);hey_value_release(same);for(size_t i=0;i<sizeof values/sizeof values[0];i++)hey_value_release(values[i]);hey_runtime_shutdown();
  check(comparison_sds_born==comparison_sds_dead,"SDS balance");check(comparison_big_born==comparison_big_dead,"BigInt balance");check(comparison_json_live==0&&comparison_json_born==comparison_json_dead,"completed JSON buffer balance");
  printf("comparison %s SDS=%llu/%llu BigInt=%llu/%llu JSON=%u/%u live=%u\n",failed?"FAIL":"PASS",comparison_sds_born,comparison_sds_dead,comparison_big_born,comparison_big_dead,comparison_json_born,comparison_json_dead,comparison_json_live);return failed?91:0;
}
