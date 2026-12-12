#include "jyt_runtime.h"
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
JytValue *diagnostic_probe_box(JytValue);
void diagnostic_probe_destructor_then_error(void);
#define S(X) jyt_string_from_range(X,sizeof(X)-1)
#define NEED(X,M) do{if(!(X)){fprintf(stderr,"FAIL %s line%d %s\n",name,__LINE__,M);return 21;}}while(0)
static int equal(JytValue v,const char *p,size_t n){return v.kind==JYT_STRING&&jyt_string_value_length(&v)==n&&(!n||!memcmp(jyt_string_value_data(&v),p,n));}
static void *worker(void *unused){(void)unused;jyt_runtime_error_silence_push();jyt_runtime_error_range("T\0H",3);JytValue e=hey_runtime_last_error_value();int ok=equal(e,"T\0H",3);jyt_value_release(e);jyt_runtime_error_silence_pop();return (void *)(long)!ok;}
int main(int argc,char **argv){if(argc!=2)return 64;const char *name=argv[1];jyt_runtime_init();
 if(!strcmp(name,"fatal")){jyt_fail(S("A\0B"));return 22;}
 hey_runtime_set_count_errors(1);
 if(!strcmp(name,"detach_failure")){
  jyt_runtime_error_silence_push();jyt_runtime_error_range("A\0B",3);atomic_store(&diagnostic_fail_detach,1);jyt_runtime_clear_error();NEED(0,"failed key detach must not return after freeing");
 }
 const char *expected="A\0B";size_t length=3;char large[1600];memset(large,'L',sizeof large);large[700]=0;
 if(!strcmp(name,"thread")){pthread_t t;NEED(!pthread_create(&t,NULL,worker,NULL),"create thread");void *result;NEED(!pthread_join(t,&result)&&result==NULL,"thread result");jyt_runtime_shutdown();puts("PASS");return 0;}
 if(!strcmp(name,"replace")){
  jyt_runtime_error_silence_push();for(int i=0;i<2000;i++){jyt_runtime_error_range(i%2?"A\0B":"C\0D",3);JytValue e=hey_runtime_last_error_value();NEED(equal(e,i%2?"A\0B":"C\0D",3),"replacement full bytes");jyt_value_release(e);}jyt_runtime_error_silence_pop();jyt_runtime_clear_error();JytValue e=hey_runtime_last_error_value();NEED(equal(e,"",0),"clear frees full owner");jyt_value_release(e);jyt_runtime_shutdown();puts("PASS");return 0;
 }
 if(!strcmp(name,"clear")){jyt_runtime_error_silence_push();jyt_runtime_error_range("A\0B",3);jyt_runtime_error_silence_pop();jyt_runtime_clear_error();JytValue e=hey_runtime_last_error_value();NEED(equal(e,"",0),"clear empty");jyt_value_release(e);jyt_runtime_shutdown();puts("PASS");return 0;}
 if(!strcmp(name,"destructor_then_error")){
  jyt_runtime_error_silence_push();diagnostic_probe_destructor_then_error();jyt_runtime_error_silence_pop();JytValue e=hey_runtime_last_error_value();NEED(equal(e,"A\0B",3),"replacement after TLS destructor");jyt_value_release(e);jyt_runtime_clear_error();jyt_runtime_shutdown();puts("PASS");return 0;
 }
 if(!strcmp(name,"snapshot")){
  jyt_runtime_error_silence_push();jyt_runtime_error_range("A\0B",3);JytValue saved=hey_runtime_last_error_value();jyt_runtime_error_range("C\0D",3);jyt_runtime_clear_error();jyt_runtime_error_silence_pop();NEED(equal(saved,"A\0B",3),"snapshot survives owner replacement and clear");jyt_value_release(saved);jyt_runtime_shutdown();puts("PASS");return 0;
 }
 int abi=!strncmp(name,"abi",3),abi_default=abi&&strstr(name,"defaults");
 JytValue abi_file=abi?(abi_default?jyt_int(5):S("f\0x")):jyt_nil();
 JytValue abi_fn=abi?(abi_default?jyt_int(6):S("g\0z")):jyt_nil();
 JytValue abi_msg=abi?S("A\0B"):jyt_nil();
 int recovering=!strcmp(name,"recovery")||!strcmp(name,"structured_recovery")||!strcmp(name,"debug_recovery")||!strcmp(name,"diagnostic_recovery")||(abi&&strstr(name,"recovery"));
 JytRuntimeRecovery recovery;if(recovering){hey_runtime_set_count_errors(0);jyt_runtime_recovery_push(&recovery);}
 JytValue borrowed=jyt_nil();
 if(!recovering||JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
  if(abi){JytValue *out=jyt_llvm_debug_fail_at_borrowed_value(&abi_file,7,9,&abi_fn,&abi_msg);jyt_llvm_release_value_ptr(out);}
  else if(!strcmp(name,"long")){expected=large;length=sizeof large;borrowed=jyt_string_from_range(large,sizeof large);jyt_fail(borrowed);}
  else if(!strcmp(name,"at")){expected="f:7:9 in g: A\0B";length=sizeof("f:7:9 in g: A\0B")-1;borrowed=S("A\0B");hey_fail_at(borrowed,"f",7,9,"g");}
  else if(!strcmp(name,"debug")||!strcmp(name,"debug_recovery")){
   (void)jyt_debug_fail_at_builtin(S("f\0x"),jyt_int(7),jyt_int(9),S("g\0z"),S("A\0B"));
  }else if(!strcmp(name,"diagnostic")||!strcmp(name,"diagnostic_recovery")||!strcmp(name,"defaults")){
   JytValue d=jyt_json_empty_object();
   if(strcmp(name,"defaults")){JytValue span=jyt_json_empty_object();span=jyt_json_put_key(span,"file",S("f\0x"));span=jyt_json_put_key(span,"start_line",jyt_int(7));span=jyt_json_put_key(span,"start_column",jyt_int(9));d=jyt_json_put_key(d,"span",span);d=jyt_json_put_key(d,"message",S("A\0B"));d=jyt_json_put_key(d,"level",S("e\0r"));}
   jyt_fail_diagnostic(d);
  }else if(!strcmp(name,"structured")||!strcmp(name,"structured_recovery")){jyt_llvm_fail_value(diagnostic_probe_box(S("A\0B")));}
  else if(!strcmp(name,"carriage")){borrowed=S("A\rB");jyt_fail(borrowed);}
  else if(!strcmp(name,"integer")){borrowed=jyt_int(42);jyt_fail(borrowed);}
  else if(!strcmp(name,"legacy_null")){jyt_runtime_error(NULL);}
  else if(!strcmp(name,"range")){jyt_runtime_error_range("A\0B",3);}
  else if(!strcmp(name,"recovery")){jyt_runtime_error_range("A\0B",3);}
  else{borrowed=S("A\0B");jyt_fail(borrowed);}
  NEED(!recovering,"error jumps out of unit");
 }else{jyt_runtime_recovery_pop(&recovery,1);}
 if(!strcmp(name,"debug")||!strcmp(name,"debug_recovery")){expected="f\0x:7:9 in g\0z: A\0B";length=sizeof("f\0x:7:9 in g\0z: A\0B")-1;}
 if(!strcmp(name,"diagnostic")||!strcmp(name,"diagnostic_recovery")){expected="e\0r: f\0x:7:9: A\0B";length=sizeof("e\0r: f\0x:7:9: A\0B")-1;}
 if(!strcmp(name,"defaults")){expected="error: <unknown>:0:0: runtime error";length=strlen(expected);}
 if(!strcmp(name,"carriage")){expected="A\rB";length=3;}
 if(!strcmp(name,"integer")){expected="42";length=2;}
 if(!strcmp(name,"legacy_null")){expected="runtime error";length=strlen(expected);}
 if(abi){expected=abi_default?"<unknown>:7:9: A\0B":"f\0x:7:9 in g\0z: A\0B";length=abi_default?sizeof("<unknown>:7:9: A\0B")-1:sizeof("f\0x:7:9 in g\0z: A\0B")-1;
  NEED(equal(abi_msg,"A\0B",3),"borrowed message unchanged");NEED(abi_default?abi_file.kind==JYT_INT:equal(abi_file,"f\0x",3),"opaque file tag and bytes unchanged");NEED(abi_default?abi_fn.kind==JYT_INT:equal(abi_fn,"g\0z",3),"opaque function tag and bytes unchanged");}
 JytValue full=hey_runtime_last_error_value();NEED(equal(full,expected,length),"full recovery bytes");jyt_value_release(full);
 if(length==3&&expected[0]=='A'&&expected[1]==0)NEED(!strcmp(jyt_runtime_last_error_message(),"A"),"legacy bounded C-string preview");
 if(recovering)NEED(jyt_runtime_error_count()==0,"caught error not process-global");else NEED(jyt_runtime_error_count()==1,"process error count unchanged");
 jyt_value_release(abi_file);jyt_value_release(abi_fn);jyt_value_release(abi_msg);jyt_value_release(borrowed);jyt_runtime_shutdown();puts("PASS");return 0;}
