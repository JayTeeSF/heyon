#include "hey_runtime.h"
#include "hey_str.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
extern HeyStr CELL_FAILURE(int64_t,HeyStr,HeyStr);
static HeyStr input,next;
static int flag,point,conditions,values,continued;
static const char message[]="cell replace failure\0tail";
int64_t CELL_CONDITION(int64_t active,HeyStr current) {
  (void)current;conditions++;
  if((point==0||point==1)&&conditions==1) {hey_runtime_fail_range(HEY_FAILURE_ARITHMETIC,message,sizeof(message)-1);continued++;}
  if(point==3&&conditions==2) {hey_runtime_fail_range(HEY_FAILURE_ARITHMETIC,message,sizeof(message)-1);continued++;}
  return active;
}
HeyStr CELL_VALUE(HeyStr value) {
  values++;
  if(point==2) {hey_runtime_fail_range(HEY_FAILURE_ARITHMETIC,message,sizeof(message)-1);continued++;}
  return hey_str_to_owned(&value);
}
static int snapshot(void){int n=hey_runtime_error_probe_begin();if(hey_runtime_error_probe_end(n))abort();return n;}
static int64_t exercise(void){HeyStr result=CELL_FAILURE(flag,input,next);continued++;hey_str_release(&result);return 0;}
int main(void) {
  hey_runtime_init();hey_runtime_error_silence_push();const unsigned lengths[]={0,1,12,13,97};
  for(int n=0;n<50;n++)for(int k=0;k<5;k++)for(point=0;point<4;point++) {
    char a[97],b[97];memset(a,97,sizeof a);memset(b,98,sizeof b);if(lengths[k]>2){a[2]=0;b[2]=0;}
    input=hey_str_from_bytes(a,lengths[k]);next=hey_str_from_bytes(b,lengths[k]);hey_str_retain(&input);hey_str_retain(&next);
    conditions=values=continued=0;flag=point!=0;int before=snapshot();
    int64_t result=hey_runtime_run_entry(exercise);
    if(result!=70||continued||snapshot()!=before+1||hey_runtime_last_failure_kind()!=HEY_FAILURE_ARITHMETIC)return 3;
    if(conditions!=(point==3?2:1)||values!=(point>=2?1:0))return 4;
    HeyValue reason=hey_runtime_last_error_value();static const char expected[]="arithmetic: cell replace failure\0tail";
    if(hey_string_length(&reason)!=sizeof(expected)-1||memcmp(hey_string_value_data(&reason),expected,sizeof(expected)-1))return 5;
    hey_value_release(reason);
    if(lengths[k]>12&&(hey_sds_refs(hey_str_data(&input))!=2||hey_sds_refs(hey_str_data(&next))!=2))return 6;
    if(memcmp(hey_str_data(&input),a,lengths[k])||memcmp(hey_str_data(&next),b,lengths[k]))return 7;
    hey_str_release(&input);hey_str_release(&input);hey_str_release(&next);hey_str_release(&next);input=hey_str_empty();next=hey_str_empty();hey_runtime_clear_error();
  }
  hey_runtime_error_silence_pop();hey_runtime_shutdown();return 0;
}
