#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern char *gate_borrowed_producer(HeyValue *,const char *,long);
extern char *gate_owned_producer(HeyValue *,const char *,long);
extern long gate_nullable_raw(HeyValue *,const char *,long);
extern long gate_nullable_box(HeyValue *,const char *,long);
extern long gate_nullable_owned(HeyValue *,const char *,long);
extern char *gate_nullable_ingress(const char *);
int main(int argc,char **argv){
 if(argc!=6)return 90;
 int bad=!strcmp(argv[2],"nul"),checked=atoi(argv[4]),recover=!strcmp(argv[5],"recovery");const char *value=!strcmp(argv[3],"null")?NULL:HEY_SDS("");
 hey_runtime_init();HeyValue *input=hey_llvm_string_range_value(bad?"a\0b":"plain",bad?3:5);
 volatile long result=-1;volatile int error=0,nonnull=0,empty=0;HeyRuntimeRecovery recovery;
 if(recover)hey_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&HEY_RUNTIME_RECOVERY_MARK(&recovery)){error=1;hey_runtime_recovery_pop(&recovery,1);}
 else{if(!strcmp(argv[1],"borrow")||!strcmp(argv[1],"own")){char *out=!strcmp(argv[1],"own")?gate_owned_producer(input,value,checked):gate_borrowed_producer(input,value,checked);nonnull=out!=NULL;empty=out&&out[0]==0;if(!strcmp(argv[1],"own"))hey_llvm_release_string_ptr(out);}else result=!strcmp(argv[1],"box")?gate_nullable_box(input,value,checked):!strcmp(argv[1],"owned")?gate_nullable_owned(input,value,checked):gate_nullable_raw(input,value,checked);
 if(recover)hey_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 long ingress=gate_nullable_ingress(NULL)!=NULL;
 hey_llvm_release_value_ptr(input);HeyValue stats=hey_allocations_value();char *json=hey_value_to_owned_cstr(stats);
 printf("RESULT %ld NONNULL %d EMPTY %d ERROR %d INGRESS %ld\nLEDGER %s\n",result,nonnull,empty,error,ingress,json);free(json);hey_value_release(stats);hey_runtime_shutdown();return 0;
}
