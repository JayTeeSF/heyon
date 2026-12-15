#include "hey_runtime.h"
#include "bool_comparisons_symbols.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern int64_t CALL_EQUAL_BOOL(int64_t,int64_t),CALL_UNEQUAL_BOOL(int64_t,int64_t),CALL_ORDERED_EQUAL(int64_t,int64_t),CALL_NESTED_EQUAL(int64_t,int64_t),CALL_FAILING_EQUAL(int64_t);
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"Bool comparisons: %s\n",message);exit(91);}}
int main(void){hey_runtime_init();for(int64_t a=0;a<2;a++)for(int64_t b=0;b<2;b++){
 check(CALL_EQUAL_BOOL(a,b)==(a==b),"equality truth table");check(CALL_UNEQUAL_BOOL(a,b)==(a!=b),"inequality truth table");check(CALL_NESTED_EQUAL(a,b)==1,"nested Bool result normalization");check(CALL_ORDERED_EQUAL(a,b)==(a==b),"once ordered equality");}
 HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){CALL_FAILING_EQUAL(1);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);int recovered_errors=hey_runtime_error_probe_begin();hey_runtime_error_probe_end(recovered_errors);check(!returned&&recovered_errors==1,"one RHS failure propagated");check(hey_runtime_last_failure_kind()==HEY_FAILURE_USER&&strstr(hey_runtime_last_error_message(),"bool_rhs"),"original first failure retained");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_runtime_shutdown();puts("Bool comparison PASS");return 0;}
