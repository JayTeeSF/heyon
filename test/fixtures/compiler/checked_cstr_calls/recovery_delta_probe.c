#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern long gate_outer(JytValue *);
extern long gate_held_delta(JytValue *);
extern JytValue *gate_outer_env(JytValue *);
extern long gate_outer_box(JytValue *);
extern long gate_outer_store(JytValue *);
int main(int argc,char **argv){
 if(argc!=4)return 90;int bad=!strcmp(argv[2],"nul"),recover=!strcmp(argv[3],"recovery"),runtime=!strcmp(argv[1],"runtime");
 jyt_runtime_init();JytValue *input=jyt_llvm_string_range_value(bad?"a\0b":!strcmp(argv[2],"empty")?"":"plain",bad?3:!strcmp(argv[2],"empty")?0:5);
 volatile int error=0;volatile long result=-1;volatile int nonnull=0,empty_string=0;JytRuntimeRecovery recovery;
 if(recover)jyt_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jyt_runtime_recovery_pop(&recovery,1);}
 else{if(runtime){JytValue *box=gate_outer_env(input);nonnull=box!=NULL;empty_string=box&&box->kind==JYT_STRING&&box->as.str.length==0;jyt_llvm_release_value_ptr(box);}else result=!strcmp(argv[1],"delta")?gate_held_delta(input):!strcmp(argv[1],"box")?gate_outer_box(input):!strcmp(argv[1],"store")?gate_outer_store(input):gate_outer(input);if(recover)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 jyt_llvm_release_value_ptr(input);JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);
 printf("RESULT %ld NONNULL %d EMPTY_STRING %d ERROR %d\nLEDGER %s\n",result,nonnull,empty_string,error,json);free(json);jyt_value_release(stats);jyt_runtime_shutdown();return 0;
}
