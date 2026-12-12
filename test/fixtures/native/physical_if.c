#include "jyt_runtime.h"
#include "jyt_str.h"
#include "if_symbols.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <stdlib.h>
extern JytStr IF_CHOOSE(int64_t,JytStr,JytStr);
extern JytStr IF_EARLY(int64_t,JytStr,JytStr);
extern JytStr IF_LIVE(int64_t,JytStr,JytStr);
extern JytStr IF_TEMPORARY(int64_t,JytStr,JytStr);
extern JytStr IF_CALLS(int64_t,JytStr,JytStr);
extern JytStr IF_NESTED(int64_t,int64_t,JytStr,JytStr);
extern JytStr IF_NESTED_EARLY(int64_t,int64_t,JytStr,JytStr);
extern int64_t IF_SCALAR(int64_t,int64_t,int64_t);
extern int64_t IF_SCALAR_CONTINUATION(int64_t,int64_t,int64_t);
extern int64_t IF_SCALAR_FACTS(int64_t);
extern int64_t IF_SCALAR_FRAME(int64_t);


#if IF_FAULT
static JytStr left_input,right_input;
static unsigned fault_flag,fault_returned;
/* Balanced snapshots use the existing thread-error count. No probe is active
 * during the recovery interval; the process-global counter counts another route. */
static int error_count_snapshot(void) {
  int count=hey_runtime_error_probe_begin();
  if(hey_runtime_error_probe_end(count))abort();
  return count;
}
/* The fault is the program's own `identity` callee failing (HEY_IF_INJECT_FAILURE=1, set by the gate). Its
 * message is unique to that callee, so the message proves the call arm reached it; a failure unwinds, so
 * nothing after it in `calls` (or here) continues. */
static int64_t exercise(void) {
  JytStr result=IF_CALLS(fault_flag,left_input,right_input);
  fault_returned++;
  jyt_str_release(&result);
  return 0;
}
#else
static int matches(JytStr value,const unsigned char *bytes,size_t length) {
  return jyt_str_length(&value)==length && !memcmp(jyt_str_data(&value),bytes,length);
}
static int64_t exercise(void) {
  const size_t lengths[]={0,1,12,13,97};
  JytStr (*const picks[])(int64_t,JytStr,JytStr)={IF_CHOOSE,IF_EARLY,IF_LIVE,IF_TEMPORARY,IF_CALLS};
  for(unsigned round=0;round<20;round++)for(unsigned mode=0;mode<3;mode++)
    for(unsigned n=0;n<sizeof lengths/sizeof lengths[0];n++)for(int flag=0;flag<2;flag++)
      for(int inner=0;inner<2;inner++)for(unsigned fn=0;fn<7;fn++) {
        unsigned char left[97],right[97],expected[97];
        for(size_t i=0;i<sizeof left;i++){left[i]=(unsigned char)(i+1);right[i]=(unsigned char)(200-i);}
        size_t l=lengths[n],r=lengths[(n+2)%5];
        if(l>2)left[2]=0;if(r>2)right[2]=0;
        JytStr a=mode==0?jyt_str_borrow_bytes((const char *)left,l):jyt_str_from_bytes((const char *)left,l);
        JytStr b;
        if(mode==2){b=jyt_str_to_owned(&a);r=l;memcpy(right,left,l);}
        else b=mode==0?jyt_str_borrow_bytes((const char *)right,r):jyt_str_from_bytes((const char *)right,r);
        int select_left=fn==3?1:(fn==5?(!flag||inner):(fn==6?(flag&&inner):flag));
        size_t length=select_left?l:r;memcpy(expected,select_left?left:right,length);
        JytStr result=fn<5?picks[fn](flag,a,b):(fn==5?IF_NESTED(flag,inner,a,b):IF_NESTED_EARLY(flag,inner,a,b));
        jyt_str_release(&a);jyt_str_release(&b);
        memset(left,0x7f,sizeof left);memset(right,0x7e,sizeof right);
        if(!matches(result,expected,length)){fprintf(stderr,"IF value mismatch mode=%u fn=%u flag=%d inner=%d length=%zu\n",mode,fn,flag,inner,length);return 3;}
        if(length>12 && (jyt_str_class(&result)!=JYT_STR_OWNED||jyt_sds_refs(jyt_str_data(&result))!=1))return 4;
        jyt_str_release(&result);
      }
  const int64_t numbers[]={INT64_MIN,-19,0,42,INT64_MAX};
  for(int flag=0;flag<2;flag++)for(unsigned n=0;n<sizeof numbers/sizeof numbers[0];n++) {
    int64_t a=numbers[n],b=numbers[(n+2)%5];
    if(IF_SCALAR(flag,a,b)!=(flag?a:b)||IF_SCALAR_CONTINUATION(flag,a,b)!=a||IF_SCALAR_FACTS(flag)!=(flag?5:6)||IF_SCALAR_FRAME(flag)!=(flag?7:8))return 5;
  }
  return 0;
}
#endif
int main(void) {
  jyt_runtime_init();
  int status=0;
#if IF_FAULT
  jyt_runtime_error_silence_push();
  const unsigned lengths[]={0,1,12,13,97};
  for(unsigned repeat=0;repeat<20;repeat++)for(unsigned alias=0;alias<2;alias++)for(unsigned n=0;n<sizeof lengths/sizeof lengths[0];n++)for(fault_flag=0;fault_flag<2;fault_flag++) {
    unsigned char bytes[97];for(unsigned i=0;i<sizeof bytes;i++)bytes[i]=(unsigned char)(i+1);
    if(lengths[n]>2)bytes[2]=0;
    left_input=jyt_str_from_bytes((const char *)bytes,lengths[n]);
    right_input=alias?jyt_str_to_owned(&left_input):jyt_str_from_bytes((const char *)bytes,lengths[n]);
    jyt_str_retain(&left_input);jyt_str_retain(&right_input);
    fault_returned=0;
    int before=error_count_snapshot();
    int64_t result=jyt_runtime_run_entry(exercise);
    size_t left_refs=lengths[n]>12?jyt_sds_refs(jyt_str_data(&left_input)):2;
    size_t right_refs=lengths[n]>12?jyt_sds_refs(jyt_str_data(&right_input)):2;
    size_t expected_refs=lengths[n]>12 && alias?4:2;
    if(result!=70||fault_returned||left_refs!=expected_refs||right_refs!=expected_refs||error_count_snapshot()!=before+1||jyt_runtime_last_failure_kind()!=JYT_FAILURE_USER||strcmp(jyt_runtime_last_error_message(),"if-branch call failure")) {
      fprintf(stderr,"IF fault result=%lld returned=%u refs=%zu/%zu count=%d/%d kind=%d/%d message=<%s> flag=%u alias=%u length=%u\n",(long long)result,fault_returned,left_refs,right_refs,error_count_snapshot(),before,(int)jyt_runtime_last_failure_kind(),(int)JYT_FAILURE_USER,jyt_runtime_last_error_message(),fault_flag,alias,lengths[n]);return 6;
    }
    if(memcmp(jyt_str_data(&left_input),bytes,lengths[n])||memcmp(jyt_str_data(&right_input),bytes,lengths[n]))return 7;
    jyt_str_release(&left_input);jyt_str_release(&left_input);jyt_str_release(&right_input);jyt_str_release(&right_input);
    jyt_runtime_clear_error();
  }
  jyt_runtime_error_silence_pop();
#else
  status=(int)jyt_runtime_run_entry(exercise);
#endif
  jyt_runtime_shutdown();
  return status;
}
