#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
extern JytStr CELL_FAILURE(int64_t,JytStr,JytStr);
static JytStr input,next;
static int flag,point,conditions,values,continued;
static const char message[]="cell replace failure\0tail";
int64_t CELL_CONDITION(int64_t active,JytStr current) {
  (void)current;conditions++;
  if((point==0||point==1)&&conditions==1) {jyt_runtime_fail_range(JYT_FAILURE_ARITHMETIC,message,sizeof(message)-1);continued++;}
  if(point==3&&conditions==2) {jyt_runtime_fail_range(JYT_FAILURE_ARITHMETIC,message,sizeof(message)-1);continued++;}
  return active;
}
JytStr CELL_VALUE(JytStr value) {
  values++;
  if(point==2) {jyt_runtime_fail_range(JYT_FAILURE_ARITHMETIC,message,sizeof(message)-1);continued++;}
  return jyt_str_to_owned(&value);
}
static int snapshot(void){int n=hey_runtime_error_probe_begin();if(hey_runtime_error_probe_end(n))abort();return n;}
static int64_t exercise(void){JytStr result=CELL_FAILURE(flag,input,next);continued++;jyt_str_release(&result);return 0;}
int main(void) {
  jyt_runtime_init();jyt_runtime_error_silence_push();const unsigned lengths[]={0,1,12,13,97};
  for(int n=0;n<50;n++)for(int k=0;k<5;k++)for(point=0;point<4;point++) {
    char a[97],b[97];memset(a,97,sizeof a);memset(b,98,sizeof b);if(lengths[k]>2){a[2]=0;b[2]=0;}
    input=jyt_str_from_bytes(a,lengths[k]);next=jyt_str_from_bytes(b,lengths[k]);jyt_str_retain(&input);jyt_str_retain(&next);
    conditions=values=continued=0;flag=point!=0;int before=snapshot();
    int64_t result=jyt_runtime_run_entry(exercise);
    if(result!=70||continued||snapshot()!=before+1||jyt_runtime_last_failure_kind()!=JYT_FAILURE_ARITHMETIC)return 3;
    if(conditions!=(point==3?2:1)||values!=(point>=2?1:0))return 4;
    JytValue reason=hey_runtime_last_error_value();static const char expected[]="arithmetic: cell replace failure\0tail";
    if(jyt_string_length(&reason)!=sizeof(expected)-1||memcmp(jyt_string_value_data(&reason),expected,sizeof(expected)-1))return 5;
    jyt_value_release(reason);
    if(lengths[k]>12&&(jyt_sds_refs(jyt_str_data(&input))!=2||jyt_sds_refs(jyt_str_data(&next))!=2))return 6;
    if(memcmp(jyt_str_data(&input),a,lengths[k])||memcmp(jyt_str_data(&next),b,lengths[k]))return 7;
    jyt_str_release(&input);jyt_str_release(&input);jyt_str_release(&next);jyt_str_release(&next);input=jyt_str_empty();next=jyt_str_empty();jyt_runtime_clear_error();
  }
  jyt_runtime_error_silence_pop();jyt_runtime_shutdown();return 0;
}
