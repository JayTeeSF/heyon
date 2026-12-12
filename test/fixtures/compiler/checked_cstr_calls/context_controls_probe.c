#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef TAIL_CONTROL
extern long gate_materialized_subject(JytValue *,long);
#else
extern long gate_materialized_subject(JytValue *);
#endif
int main(int argc,char **argv){
 if(argc!=3)return 90;int bad=!strcmp(argv[1],"nul"),recover=!strcmp(argv[2],"recovery");jyt_runtime_init();JytValue *input=jyt_llvm_string_range_value(bad?"a\0b":"plain",bad?3:5);volatile long result=-1;volatile int error=0;JytRuntimeRecovery recovery;if(recover)jyt_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jyt_runtime_recovery_pop(&recovery,1);}else{
#ifdef TAIL_CONTROL
 result=gate_materialized_subject(input,1);
#else
 result=gate_materialized_subject(input);
#endif
 if(recover)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 jyt_llvm_release_value_ptr(input);JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);printf("RESULT %ld ERROR %d\nLEDGER %s\n",result,error,json);free(json);jyt_value_release(stats);jyt_runtime_shutdown();return 0;
}
