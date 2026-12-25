#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
static atomic_int diagnostic_fail_detach;
/* Test-only one-shot failure; all other calls are the real POSIX operation. */
int diagnostic_test_setspecific(pthread_key_t key, const void *value) {
  if (!value && atomic_exchange(&diagnostic_fail_detach,0)) return EINVAL;
  return pthread_setspecific(key,value);
}
HeyValue *diagnostic_probe_box(HeyValue);
void diagnostic_probe_destructor_then_error(void);
#define S(X) hey_string_from_range(X,sizeof(X)-1)
#define NEED(X,M) do{if(!(X)){fprintf(stderr,"FAIL %s line%d %s\n",name,__LINE__,M);return 21;}}while(0)
static int equal(HeyValue v,const char *p,size_t n){return v.kind==HEY_STRING&&hey_string_value_length(&v)==n&&(!n||!memcmp(hey_string_value_data(&v),p,n));}
static void *worker(void *unused){(void)unused;hey_runtime_error_silence_push();hey_runtime_error_range("T\0H",3);HeyValue e=hey_runtime_last_error_value();int ok=equal(e,"T\0H",3);hey_value_release(e);hey_runtime_error_silence_pop();return (void *)(long)!ok;}
int main(int argc,char **argv){if(argc!=2)return 64;const char *name=argv[1];hey_runtime_init();
 if(!strcmp(name,"fatal")){hey_fail(S("A\0B"));return 22;}
 hey_runtime_set_count_errors(1);
 if(!strcmp(name,"detach_failure")){
  hey_runtime_error_silence_push();hey_runtime_error_range("A\0B",3);atomic_store(&diagnostic_fail_detach,1);hey_runtime_clear_error();NEED(0,"failed key detach must not return after freeing");
 }
 const char *expected="A\0B";size_t length=3;char large[1600];memset(large,'L',sizeof large);large[700]=0;
 if(!strcmp(name,"thread")){pthread_t t;NEED(!pthread_create(&t,NULL,worker,NULL),"create thread");void *result;NEED(!pthread_join(t,&result)&&result==NULL,"thread result");hey_runtime_shutdown();puts("PASS");return 0;}
 if(!strcmp(name,"replace")){
  hey_runtime_error_silence_push();for(int i=0;i<2000;i++){hey_runtime_error_range(i%2?"A\0B":"C\0D",3);HeyValue e=hey_runtime_last_error_value();NEED(equal(e,i%2?"A\0B":"C\0D",3),"replacement full bytes");hey_value_release(e);}hey_runtime_error_silence_pop();hey_runtime_clear_error();HeyValue e=hey_runtime_last_error_value();NEED(equal(e,"",0),"clear frees full owner");hey_value_release(e);hey_runtime_shutdown();puts("PASS");return 0;
 }
 if(!strcmp(name,"clear")){hey_runtime_error_silence_push();hey_runtime_error_range("A\0B",3);hey_runtime_error_silence_pop();hey_runtime_clear_error();HeyValue e=hey_runtime_last_error_value();NEED(equal(e,"",0),"clear empty");hey_value_release(e);hey_runtime_shutdown();puts("PASS");return 0;}
 if(!strcmp(name,"destructor_then_error")){
  hey_runtime_error_silence_push();diagnostic_probe_destructor_then_error();hey_runtime_error_silence_pop();HeyValue e=hey_runtime_last_error_value();NEED(equal(e,"A\0B",3),"replacement after TLS destructor");hey_value_release(e);hey_runtime_clear_error();hey_runtime_shutdown();puts("PASS");return 0;
 }
 if(!strcmp(name,"snapshot")){
  hey_runtime_error_silence_push();hey_runtime_error_range("A\0B",3);HeyValue saved=hey_runtime_last_error_value();hey_runtime_error_range("C\0D",3);hey_runtime_clear_error();hey_runtime_error_silence_pop();NEED(equal(saved,"A\0B",3),"snapshot survives owner replacement and clear");hey_value_release(saved);hey_runtime_shutdown();puts("PASS");return 0;
 }
 int abi=!strncmp(name,"abi",3),abi_default=abi&&strstr(name,"defaults");
 HeyValue abi_file=abi?(abi_default?hey_int(5):S("f\0x")):hey_nil();
 HeyValue abi_fn=abi?(abi_default?hey_int(6):S("g\0z")):hey_nil();
 HeyValue abi_msg=abi?S("A\0B"):hey_nil();
 int recovering=!strcmp(name,"recovery")||!strcmp(name,"structured_recovery")||!strcmp(name,"debug_recovery")||!strcmp(name,"diagnostic_recovery")||(abi&&strstr(name,"recovery"));
 HeyRuntimeRecovery recovery;if(recovering){hey_runtime_set_count_errors(0);hey_runtime_recovery_push(&recovery);}
 HeyValue borrowed=hey_nil();
 if(!recovering||HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
  if(abi){HeyValue *out=hey_llvm_debug_fail_at_borrowed_value(&abi_file,7,9,&abi_fn,&abi_msg);hey_llvm_release_value_ptr(out);}
  else if(!strcmp(name,"long")){expected=large;length=sizeof large;borrowed=hey_string_from_range(large,sizeof large);hey_fail(borrowed);}
  else if(!strcmp(name,"at")){expected="f:7:9 in g: A\0B";length=sizeof("f:7:9 in g: A\0B")-1;borrowed=S("A\0B");hey_fail_at(borrowed,"f",7,9,"g");}
  else if(!strcmp(name,"debug")||!strcmp(name,"debug_recovery")){
   (void)hey_debug_fail_at_builtin(S("f\0x"),hey_int(7),hey_int(9),S("g\0z"),S("A\0B"));
  }else if(!strcmp(name,"diagnostic")||!strcmp(name,"diagnostic_recovery")||!strcmp(name,"defaults")){
   HeyValue d=hey_json_empty_object();
   if(strcmp(name,"defaults")){HeyValue span=hey_json_empty_object();span=hey_json_put_key(span,"file",S("f\0x"));span=hey_json_put_key(span,"start_line",hey_int(7));span=hey_json_put_key(span,"start_column",hey_int(9));d=hey_json_put_key(d,"span",span);d=hey_json_put_key(d,"message",S("A\0B"));d=hey_json_put_key(d,"level",S("e\0r"));}
   hey_fail_diagnostic(d);
  }else if(!strcmp(name,"structured")||!strcmp(name,"structured_recovery")){hey_llvm_fail_value(diagnostic_probe_box(S("A\0B")));}
  else if(!strcmp(name,"carriage")){borrowed=S("A\rB");hey_fail(borrowed);}
  else if(!strcmp(name,"integer")){borrowed=hey_int(42);hey_fail(borrowed);}
  else if(!strcmp(name,"legacy_null")){hey_runtime_error(NULL);}
  else if(!strcmp(name,"range")){hey_runtime_error_range("A\0B",3);}
  else if(!strcmp(name,"recovery")){hey_runtime_error_range("A\0B",3);}
  else{borrowed=S("A\0B");hey_fail(borrowed);}
  NEED(!recovering,"error jumps out of unit");
 }else{hey_runtime_recovery_pop(&recovery,1);}
 if(!strcmp(name,"debug")||!strcmp(name,"debug_recovery")){expected="f\0x:7:9 in g\0z: A\0B";length=sizeof("f\0x:7:9 in g\0z: A\0B")-1;}
 if(!strcmp(name,"diagnostic")||!strcmp(name,"diagnostic_recovery")){expected="e\0r: f\0x:7:9: A\0B";length=sizeof("e\0r: f\0x:7:9: A\0B")-1;}
 if(!strcmp(name,"defaults")){expected="error: <unknown>:0:0: runtime error";length=strlen(expected);}
 if(!strcmp(name,"carriage")){expected="A\rB";length=3;}
 if(!strcmp(name,"integer")){expected="42";length=2;}
 if(!strcmp(name,"legacy_null")){expected="runtime error";length=strlen(expected);}
 if(abi){expected=abi_default?"<unknown>:7:9: A\0B":"f\0x:7:9 in g\0z: A\0B";length=abi_default?sizeof("<unknown>:7:9: A\0B")-1:sizeof("f\0x:7:9 in g\0z: A\0B")-1;
  NEED(equal(abi_msg,"A\0B",3),"borrowed message unchanged");NEED(abi_default?abi_file.kind==HEY_INT:equal(abi_file,"f\0x",3),"opaque file tag and bytes unchanged");NEED(abi_default?abi_fn.kind==HEY_INT:equal(abi_fn,"g\0z",3),"opaque function tag and bytes unchanged");}
 HeyValue full=hey_runtime_last_error_value();NEED(equal(full,expected,length),"full recovery bytes");hey_value_release(full);
 if(length==3&&expected[0]=='A'&&expected[1]==0)NEED(!strcmp(hey_runtime_last_error_message(),"A"),"legacy bounded C-string preview");
 if(recovering)NEED(hey_runtime_error_count()==0,"caught error not process-global");else NEED(hey_runtime_error_count()==1,"process error count unchanged");
 hey_value_release(abi_file);hey_value_release(abi_fn);hey_value_release(abi_msg);hey_value_release(borrowed);hey_runtime_shutdown();puts("PASS");return 0;}
