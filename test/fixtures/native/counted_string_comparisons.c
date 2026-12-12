#include "counted_string_comparisons_runtime.c"
#include "counted_string_comparisons_symbols.h"
extern int64_t CALL_EQUAL(JytStr,JytStr),CALL_NOT_EQUAL(JytStr,JytStr),CALL_LESS(JytStr,JytStr),CALL_LESS_EQUAL(JytStr,JytStr),CALL_GREATER(JytStr,JytStr),CALL_GREATER_EQUAL(JytStr,JytStr),CALL_LOOP(JytStr,JytStr),CALL_EFFECTS(JytStr,JytStr),CALL_FAILURE(JytStr,JytStr);
extern int64_t CALL_NONEMPTY(JytStr),CALL_COUNTED(JytStr);
static int failed;
static void check(int ok,const char *name){if(!ok){fprintf(stderr,"String comparison: %s\n",name);failed=1;}}
int main(void){
 jyt_runtime_init();JytStr values[]={jyt_str_from_bytes("",0),jyt_str_from_bytes("a",1),jyt_str_from_bytes("a\0b",3),jyt_str_from_bytes("a\0c",3),jyt_str_from_bytes("abcdefghijkl",12),jyt_str_from_bytes("abcdefghijklm",13),jyt_str_from_bytes("same prefix but distinct long suffix A",sizeof("same prefix but distinct long suffix A")-1),jyt_str_from_bytes("same prefix but distinct long suffix B",sizeof("same prefix but distinct long suffix B")-1),jyt_str_from_bytes("\xc3\xa9",2),jyt_str_from_bytes("\xf0\x9f\x90\x88",4),jyt_str_from_static(JYT_SDS("a static counted String including\0tail"))};
 JytStr borrowed=jyt_str_slice(&values[6],1,30);JytStr alias=values[6];jyt_str_retain(&alias);JytStr pairs[13];for(int i=0;i<11;i++)pairs[i]=values[i];pairs[11]=borrowed;pairs[12]=alias;
 unsigned long long boxes=string_boxes,born=string_sds_born;
 for(int round=0;round<100;round++)for(int i=0;i<13;i++)for(int j=0;j<13;j++){
  const JytStr *a=&pairs[i],*b=&pairs[j];size_t n=a->length<b->length?a->length:b->length;int order=memcmp(jyt_str_data(a),jyt_str_data(b),n);if(!order)order=(a->length>b->length)-(a->length<b->length);int equal=!order;
  check(CALL_EQUAL(*a,*b)==equal&&CALL_NOT_EQUAL(*a,*b)==!equal,"counted equality");check(CALL_LESS(*a,*b)==(order<0)&&CALL_LESS_EQUAL(*a,*b)==(order<=0)&&CALL_GREATER(*a,*b)==(order>0)&&CALL_GREATER_EQUAL(*a,*b)==(order>=0),"unsigned counted byte ordering");
 }
 check(string_boxes==boxes,"direct comparisons allocated boxes");check(string_sds_born==born,"direct comparisons allocated String backing");
 check(!CALL_NONEMPTY(values[0])&&CALL_NONEMPTY(values[1]),"empty literal");check(CALL_COUNTED(values[2])&&!CALL_COUNTED(values[3]),"decoded NUL literal");
 for(int i=0;i<1000;i++)check(CALL_LOOP(values[6],values[7])==1,"String loop comparison and mutation");check(string_boxes==boxes,"String loop comparisons allocated boxes");
 check(CALL_EFFECTS(values[1],values[2])==1,"once source operands");
 JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){(void)CALL_FAILURE(values[6],values[7]);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"one operand failure");check(strstr(jyt_runtime_last_error_message(),"arithmetic: / by zero")!=NULL,"first error diagnostic");check(jyt_thread_errors.frames==frame,"owner frame restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();check(CALL_EQUAL(values[6],alias),"borrowed original survives failure");
 jyt_str_release(&alias);jyt_str_release(&borrowed);for(int i=0;i<11;i++)jyt_str_release(&values[i]);jyt_runtime_shutdown();check(string_sds_born==string_sds_dead,"SDS balanced");printf("String comparison %s SDS=%llu/%llu comparison_boxes=0\n",failed?"FAIL":"PASS",string_sds_born,string_sds_dead);return failed?91:0;
}
