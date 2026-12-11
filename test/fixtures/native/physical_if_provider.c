#include "hey_runtime.h"
#include "hey_str.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
extern HeyStr IF_IMPORTED(int64_t,HeyStr,HeyStr);
#if IF_FAULT
static HeyStr left_input,right_input;
static int flag,calls,continued;
HeyStr IF_PROVIDER(int64_t condition,HeyStr left,HeyStr right) {
  (void)condition;(void)left;(void)right;calls++;
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"imported IF failure");
  continued++;return hey_str_empty();
}
static int snapshot(void) {
  int n=hey_runtime_error_probe_begin();
  if(hey_runtime_error_probe_end(n))abort();return n;
}
static int64_t exercise(void) {
  HeyStr result=IF_IMPORTED(flag,left_input,right_input);
  continued++;hey_str_release(&result);return 0;
}
#else
static int64_t exercise(void) {
  size_t lengths[]={0,1,12,13,97};
  for(int repeat=0;repeat<20;repeat++)for(int mode=0;mode<3;mode++)
    for(int n=0;n<5;n++)for(int flag=0;flag<2;flag++) {
      unsigned char a[97],b[97],expected[97];
      for(int i=0;i<97;i++){a[i]=(unsigned char)(i+1);b[i]=(unsigned char)(200-i);}
      size_t al=lengths[n],bl=lengths[(n+2)%5];
      if(al>2)a[2]=0;if(bl>2)b[2]=0;
      HeyStr left=mode==0?hey_str_borrow_bytes((const char*)a,al):hey_str_from_bytes((const char*)a,al);
      HeyStr right;
      if(mode==2){right=hey_str_to_owned(&left);bl=al;memcpy(b,a,al);}
      else right=mode==0?hey_str_borrow_bytes((const char*)b,bl):hey_str_from_bytes((const char*)b,bl);
      size_t length=flag?al:bl;memcpy(expected,flag?a:b,length);
      HeyStr result=IF_IMPORTED(flag,left,right);
      hey_str_release(&left);hey_str_release(&right);
      memset(a,127,sizeof a);memset(b,126,sizeof b);
      if(hey_str_length(&result)!=length||memcmp(hey_str_data(&result),expected,length))return 3;
      if(length>12&&(hey_str_class(&result)!=HEY_STR_OWNED||hey_sds_refs(hey_str_data(&result))!=1))return 4;
      hey_str_release(&result);
    }
  return 0;
}
#endif
int main(void) {
  hey_runtime_init();int status=0;
#if IF_FAULT
  hey_runtime_error_silence_push();
  const unsigned lengths[]={0,1,12,13,97};
  for(int repeat=0;repeat<20;repeat++)for(int alias=0;alias<2;alias++)for(int n=0;n<5;n++)for(flag=0;flag<2;flag++) {
    char bytes[97];memset(bytes,'x',sizeof bytes);bytes[2]=0;
    left_input=hey_str_from_bytes(bytes,lengths[n]);
    right_input=alias?hey_str_to_owned(&left_input):hey_str_from_bytes(bytes,lengths[n]);
    int before=snapshot();int old_calls=calls;
    int64_t status=hey_runtime_run_entry(exercise);
    if(status!=70||calls!=old_calls+1||continued||snapshot()!=before+1||hey_runtime_last_failure_kind()!=HEY_FAILURE_ARITHMETIC||strcmp(hey_runtime_last_error_message(),"arithmetic: imported IF failure"))return 5;
    if(lengths[n]>12&&hey_sds_refs(hey_str_data(&left_input))!=(alias?2:1))return 6;
    if(lengths[n]>12&&!alias&&hey_sds_refs(hey_str_data(&right_input))!=1)return 7;
    if(memcmp(hey_str_data(&left_input),bytes,lengths[n])||memcmp(hey_str_data(&right_input),bytes,lengths[n]))return 8;
    hey_str_release(&left_input);hey_str_release(&right_input);hey_runtime_clear_error();
  }
  hey_runtime_error_silence_pop();
#else
  status=(int)hey_runtime_run_entry(exercise);
#endif
  hey_runtime_shutdown();return status;
}
