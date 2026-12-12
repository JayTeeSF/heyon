#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
extern int64_t LOOP_GUARDED(void);
extern int64_t LOOP_MANY(int64_t);
extern JytStr LOOP_OWNED(int64_t,JytStr);
extern JytStr LOOP_EARLY(int64_t,JytStr);
#if LOOP_FAULT
static JytStr input;
static int flag,continued;
/* The fault is the program's own condition_borrow failing (HEY_LOOP_INJECT_FAILURE_ON, a source-level fault).
 * test 0: flag=0, fail on `false` -> the first header call fails.  test 1: flag=1, fail on `true` -> the first
 * call fails.  test 2: flag=1, fail on `false` -> the first call (true) runs the body, which clears the flag,
 * and the SECOND header call fails: exactly the old fail_at=2 case, now decided by the program's own values. */
static int snapshot(void){int n=hey_runtime_error_probe_begin();if(hey_runtime_error_probe_end(n))abort();return n;}
static int64_t exercise(void){JytStr r=LOOP_OWNED(flag,input);continued++;jyt_str_release(&r);return 0;}
#else
static int64_t exercise(void) {
  /* A stale/hoisted condition returns false on its second body visit, so the
   * actual producer-poison control fails quickly without an infinite loop. */
  if(LOOP_GUARDED()!=1)return 3;
  for(int n=0;n<10000;n++)for(int f=0;f<2;f++)if(LOOP_MANY(f)!=0)return 4;
  const unsigned lengths[]={0,1,12,13,97};
  JytStr(*functions[])(int64_t,JytStr)={LOOP_OWNED,LOOP_EARLY};
  for(int n=0;n<100;n++)for(int mode=0;mode<3;mode++)for(int k=0;k<5;k++)for(int f=0;f<2;f++)for(int fn=0;fn<2;fn++) {
    char bytes[97],expected[97];for(int i=0;i<97;i++)bytes[i]=(char)('a'+i%26);if(lengths[k]>2)bytes[2]=0;memcpy(expected,bytes,lengths[k]);
    JytStr source=mode==0?jyt_str_borrow_bytes(bytes,lengths[k]):jyt_str_from_bytes(bytes,lengths[k]);
    JytStr alias=jyt_str_empty();if(mode==2)alias=jyt_str_to_owned(&source);
    JytStr result=functions[fn](f,source);jyt_str_release(&source);jyt_str_release(&alias);memset(bytes,127,sizeof bytes);
    if(jyt_str_length(&result)!=lengths[k]||memcmp(jyt_str_data(&result),expected,lengths[k]))return 5;
    if(lengths[k]>12&&(jyt_str_class(&result)!=JYT_STR_OWNED||jyt_sds_refs(jyt_str_data(&result))!=1))return 6;
    jyt_str_release(&result);
  }
  return 0;
}
#endif
int main(void) {
  jyt_runtime_init();int status=0;
#if LOOP_FAULT
  jyt_runtime_error_silence_push();const unsigned lengths[]={0,1,12,13,97};
  for(int n=0;n<20;n++)for(int k=0;k<5;k++)for(int test=0;test<3;test++) {
    char bytes[97];memset(bytes,'x',sizeof bytes);if(lengths[k]>2)bytes[2]=0;
    input=jyt_str_from_bytes(bytes,lengths[k]);jyt_str_retain(&input);
    flag=test==0?0:1;setenv("HEY_LOOP_INJECT_FAILURE_ON",test==1?"true":"false",1);continued=0;int before=snapshot();
    int64_t result=jyt_runtime_run_entry(exercise);
    if(result!=70||continued||snapshot()!=before+1||jyt_runtime_last_failure_kind()!=JYT_FAILURE_USER||strcmp(jyt_runtime_last_error_message(),"loop condition failure"))return 7;
    if(lengths[k]>12&&jyt_sds_refs(jyt_str_data(&input))!=2)return 8;
    if(memcmp(jyt_str_data(&input),bytes,lengths[k]))return 9;
    jyt_str_release(&input);jyt_str_release(&input);input=jyt_str_empty();jyt_runtime_clear_error();
  }
  jyt_runtime_error_silence_pop();unsetenv("HEY_LOOP_INJECT_FAILURE_ON");
#else
  status=(int)jyt_runtime_run_entry(exercise);
#endif
  jyt_runtime_shutdown();return status;
}
