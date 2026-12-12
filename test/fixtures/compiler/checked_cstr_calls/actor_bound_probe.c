#include "jyt_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern void hey_actor_listener(JytActor *,void *);
extern void hey_actor_step_listener(JytActor *,void *,JytValue *);
static atomic_int error_seen, state_seen;
static int use_recovery;
static void step(JytActor *self,void *arg,JytValue *msg){
 int before=0;JytRuntimeRecovery recovery;
 if(use_recovery)jyt_runtime_recovery_push(&recovery);else before=hey_runtime_error_probe_begin();
 int error=0;
 if(use_recovery&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jyt_runtime_recovery_pop(&recovery,1);}
 else{hey_actor_step_listener(self,arg,msg);if(use_recovery)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 JytValue state=jyt_actor_arg_clone(arg,1);atomic_store(&state_seen,state.kind==JYT_INT&&state.as.int_value==9);jyt_value_release(state);atomic_store(&error_seen,error);
}
static void threaded(JytActor *self,void *arg){
 int before=0;JytRuntimeRecovery recovery;
 if(use_recovery)jyt_runtime_recovery_push(&recovery);else before=hey_runtime_error_probe_begin();
 int error=0;
 if(use_recovery&&JYT_RUNTIME_RECOVERY_MARK(&recovery)){error=1;jyt_runtime_recovery_pop(&recovery,1);}
 else{hey_actor_listener(self,arg);if(use_recovery)jyt_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 atomic_store(&error_seen,error);atomic_store(&state_seen,1);
}
int main(int argc,char **argv){
 if(argc!=4)return 90;
 int bad=!strcmp(argv[2],"nul"),pooled=!strcmp(argv[1],"pooled");use_recovery=!strcmp(argv[3],"recovery");
 jyt_runtime_init();
 JytValue *seed=jyt_llvm_int_value(123),*initial=jyt_llvm_int_value(5);JytValue *args[]={seed,initial};
 JytValue *actor=pooled?hey_llvm_actor_spawn_pooled_values("checked",step,2,args):hey_llvm_actor_spawn_values("checked",threaded,1,args);
 jyt_llvm_release_value_ptr(seed);jyt_llvm_release_value_ptr(initial);
 JytValue *message=jyt_llvm_string_range_value(bad?"a\0b":"plain",bad?3:5);
 jyt_llvm_actor_send_value_ptr(actor,message);jyt_llvm_release_value_ptr(message);
 jyt_llvm_actor_stop_value_ptr(actor);jyt_llvm_actor_join_value_ptr(actor);jyt_llvm_release_value_ptr(actor);
 int error=atomic_load(&error_seen),state=atomic_load(&state_seen);
 JytValue stats=jyt_allocations_value();char *json=jyt_value_to_owned_cstr(stats);
 printf("ERROR %d STATE %d\nLEDGER %s\n",error,state,json);free(json);jyt_value_release(stats);jyt_runtime_shutdown();
 return error!=bad||!state;
}
