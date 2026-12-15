#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern long gate_outer(HeyValue *);
extern long gate_held_delta(HeyValue *);
extern HeyValue *gate_outer_env(HeyValue *);
extern long gate_outer_box(HeyValue *);
extern long gate_outer_store(HeyValue *);
int main(int argc,char **argv){
 if(argc!=4)return 90;int bad=!strcmp(argv[2],"nul"),recover=!strcmp(argv[3],"recovery"),runtime=!strcmp(argv[1],"runtime");
 hey_runtime_init();HeyValue *input=hey_llvm_string_range_value(bad?"a\0b":!strcmp(argv[2],"empty")?"":"plain",bad?3:!strcmp(argv[2],"empty")?0:5);
 volatile int error=0;volatile long result=-1;volatile int nonnull=0,empty_string=0;HeyRuntimeRecovery recovery;
 if(recover)hey_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&HEY_RUNTIME_RECOVERY_MARK(&recovery)){error=1;hey_runtime_recovery_pop(&recovery,1);}
 else{if(runtime){HeyValue *box=gate_outer_env(input);nonnull=box!=NULL;empty_string=box&&box->kind==HEY_STRING&&box->as.str.length==0;hey_llvm_release_value_ptr(box);}else result=!strcmp(argv[1],"delta")?gate_held_delta(input):!strcmp(argv[1],"box")?gate_outer_box(input):!strcmp(argv[1],"store")?gate_outer_store(input):gate_outer(input);if(recover)hey_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 hey_llvm_release_value_ptr(input);HeyValue stats=hey_allocations_value();char *json=hey_value_to_owned_cstr(stats);
 printf("RESULT %ld NONNULL %d EMPTY_STRING %d ERROR %d\nLEDGER %s\n",result,nonnull,empty_string,error,json);free(json);hey_value_release(stats);hey_runtime_shutdown();return 0;
}
