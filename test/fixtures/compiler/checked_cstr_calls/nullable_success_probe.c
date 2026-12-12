#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern char *gate_borrowed_producer(JytValue *,const char *,long);
extern char *gate_owned_producer(JytValue *,const char *,long);
extern long gate_nullable_raw(JytValue *,const char *,long);
extern long gate_nullable_box(JytValue *,const char *,long);
extern long gate_nullable_owned(JytValue *,const char *,long);
extern char *gate_nullable_ingress(const char *);
int main(int argc,char **argv){
 if(argc!=6)return 90;
 int bad=!strcmp(argv[2],"nul"),checked=atoi(argv[4]),recover=!strcmp(argv[5],"recovery");const char *value=!strcmp(argv[3],"null")?NULL:JYT_SDS("");
 jyt_runtime_init();JytValue *input=jyt_llvm_string_range_value(bad?"a\0b":"plain",bad?3:5);
 volatile long result=-1;volatile int error=0,nonnull=0,empty=0;JytRuntimeRecovery recovery;
 if(recover)jyt_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jyt_runtime_recovery_pop(&recovery,1);}
 else{if(!strcmp(argv[1],"borrow")||!strcmp(argv[1],"own")){char *out=!strcmp(argv[1],"own")?gate_owned_producer(input,value,checked):gate_borrowed_producer(input,value,checked);nonnull=out!=NULL;empty=out&&out[0]==0;if(!strcmp(argv[1],"own"))jyt_llvm_release_string_ptr(out);}else result=!strcmp(argv[1],"box")?gate_nullable_box(input,value,checked):!strcmp(argv[1],"owned")?gate_nullable_owned(input,value,checked):gate_nullable_raw(input,value,checked);
 if(recover)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 long ingress=gate_nullable_ingress(NULL)!=NULL;
 jyt_llvm_release_value_ptr(input);JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);
 printf("RESULT %ld NONNULL %d EMPTY %d ERROR %d INGRESS %ld\nLEDGER %s\n",result,nonnull,empty,error,ingress,json);free(json);jyt_value_release(stats);jyt_runtime_shutdown();return 0;
}
