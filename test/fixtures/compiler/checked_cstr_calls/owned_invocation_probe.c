#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern long gate_invocation_subject(JytValue *,JytValue *,JytValue *);
extern long gate_invocation_ingress(JytValue *);
static int invocations;
/* The proven compiled-entry carrier contract: a rejected raw conversion reports
 * once and answers physical NULL; every success, logical nil included, answers
 * a NONNULL box. */
static JytValue *entry(JytValue **argv,long argc){
 ++invocations;
 (void)argc;JytValue *left=argv[0];
 if(left->kind==JYT_NIL)return jyt_llvm_nil_value();
 if(left->kind==JYT_STRING&&memchr(left->as.string_value,0,left->as.str.length)){jyt_runtime_error("raw String ABI: embedded NUL cannot cross a C-string boundary");return NULL;}
 return hey_llvm_string_value(HEY_SDS_ARG("ok"));
}
int main(int argc,char **argv){
 if(argc!=4)return 90;
 int recover=!strcmp(argv[3],"recovery"),ingress=!strcmp(argv[1],"ingress");const char *mode=argv[2];
 jyt_runtime_init();
 JytValue *left=!strcmp(mode,"nil")?jyt_llvm_nil_value():!strcmp(mode,"nul")?jyt_llvm_string_range_value("a\0b",3):hey_llvm_string_value(HEY_SDS_ARG("plain"));
 JytValue *right=jyt_llvm_int_value(7);JytValue *work=hey_llvm_callable_direct_effect_value("work",2,entry,0);
 volatile long result=-1;volatile int error=0;JytRuntimeRecovery recovery;
 if(recover)jyt_runtime_recovery_push(&recovery);int before=recover?0:hey_runtime_error_probe_begin();
 if(recover&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jyt_runtime_recovery_pop(&recovery,1);}
 else{result=ingress?gate_invocation_ingress(left):gate_invocation_subject(work,left,right);
 if(recover)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 jyt_llvm_release_value_ptr(work);jyt_llvm_release_value_ptr(right);jyt_llvm_release_value_ptr(left);
 JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);
 printf("RESULT %ld ERROR %d\nINVOCATIONS %d\nLEDGER %s\n",result,error,invocations,json);free(json);jyt_value_release(stats);jyt_runtime_shutdown();return 0;
}
