#include "counted_string_comparisons_runtime.c"
#include "counted_string_comparisons_symbols.h"
extern int64_t CALL_EQUAL(HeyStr,HeyStr),CALL_NOT_EQUAL(HeyStr,HeyStr),CALL_LESS(HeyStr,HeyStr),CALL_LESS_EQUAL(HeyStr,HeyStr),CALL_GREATER(HeyStr,HeyStr),CALL_GREATER_EQUAL(HeyStr,HeyStr),CALL_LOOP(HeyStr,HeyStr),CALL_EFFECTS(HeyStr,HeyStr),CALL_FAILURE(HeyStr,HeyStr);
extern int64_t CALL_NONEMPTY(HeyStr),CALL_COUNTED(HeyStr);
static int failed;
static void check(int ok,const char *name){if(!ok){fprintf(stderr,"String comparison: %s\n",name);failed=1;}}
int main(void){
 hey_runtime_init();HeyStr values[]={hey_str_from_bytes("",0),hey_str_from_bytes("a",1),hey_str_from_bytes("a\0b",3),hey_str_from_bytes("a\0c",3),hey_str_from_bytes("abcdefghijkl",12),hey_str_from_bytes("abcdefghijklm",13),hey_str_from_bytes("same prefix but distinct long suffix A",sizeof("same prefix but distinct long suffix A")-1),hey_str_from_bytes("same prefix but distinct long suffix B",sizeof("same prefix but distinct long suffix B")-1),hey_str_from_bytes("\xc3\xa9",2),hey_str_from_bytes("\xf0\x9f\x90\x88",4),hey_str_from_static(HEY_SDS("a static counted String including\0tail"))};
 HeyStr borrowed=hey_str_slice(&values[6],1,30);HeyStr alias=values[6];hey_str_retain(&alias);HeyStr pairs[13];for(int i=0;i<11;i++)pairs[i]=values[i];pairs[11]=borrowed;pairs[12]=alias;
 unsigned long long boxes=string_boxes,born=string_sds_born;
 for(int round=0;round<100;round++)for(int i=0;i<13;i++)for(int j=0;j<13;j++){
  const HeyStr *a=&pairs[i],*b=&pairs[j];size_t n=a->length<b->length?a->length:b->length;int order=memcmp(hey_str_data(a),hey_str_data(b),n);if(!order)order=(a->length>b->length)-(a->length<b->length);int equal=!order;
  check(CALL_EQUAL(*a,*b)==equal&&CALL_NOT_EQUAL(*a,*b)==!equal,"counted equality");check(CALL_LESS(*a,*b)==(order<0)&&CALL_LESS_EQUAL(*a,*b)==(order<=0)&&CALL_GREATER(*a,*b)==(order>0)&&CALL_GREATER_EQUAL(*a,*b)==(order>=0),"unsigned counted byte ordering");
 }
 check(string_boxes==boxes,"direct comparisons allocated boxes");check(string_sds_born==born,"direct comparisons allocated String backing");
 check(!CALL_NONEMPTY(values[0])&&CALL_NONEMPTY(values[1]),"empty literal");check(CALL_COUNTED(values[2])&&!CALL_COUNTED(values[3]),"decoded NUL literal");
 for(int i=0;i<1000;i++)check(CALL_LOOP(values[6],values[7])==1,"String loop comparison and mutation");check(string_boxes==boxes,"String loop comparisons allocated boxes");
 check(CALL_EFFECTS(values[1],values[2])==1,"once source operands");
 HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){(void)CALL_FAILURE(values[6],values[7]);returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"one operand failure");check(strstr(hey_runtime_last_error_message(),"arithmetic: / by zero")!=NULL,"first error diagnostic");check(hey_thread_errors.frames==frame,"owner frame restored");hey_runtime_error_silence_pop();hey_runtime_clear_error();check(CALL_EQUAL(values[6],alias),"borrowed original survives failure");
 hey_str_release(&alias);hey_str_release(&borrowed);for(int i=0;i<11;i++)hey_str_release(&values[i]);hey_runtime_shutdown();check(string_sds_born==string_sds_dead,"SDS balanced");printf("String comparison %s SDS=%llu/%llu comparison_boxes=0\n",failed?"FAIL":"PASS",string_sds_born,string_sds_dead);return failed?91:0;
}
