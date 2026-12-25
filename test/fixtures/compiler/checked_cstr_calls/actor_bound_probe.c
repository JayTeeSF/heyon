#include "hey_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern void hey_actor_listener(HeyActor *,void *);
extern void hey_actor_step_listener(HeyActor *,void *,HeyValue *);
static atomic_int error_seen, state_seen;
static int use_recovery;
static void step(HeyActor *self,void *arg,HeyValue *msg){
 int before=0;HeyRuntimeRecovery recovery;
 if(use_recovery)hey_runtime_recovery_push(&recovery);else before=hey_runtime_error_probe_begin();
 int error=0;
 if(use_recovery&&HEY_RUNTIME_RECOVERY_MARK(&recovery)){error=1;hey_runtime_recovery_pop(&recovery,1);}
 else{hey_actor_step_listener(self,arg,msg);if(use_recovery)hey_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 HeyValue state=hey_actor_arg_clone(arg,1);atomic_store(&state_seen,state.kind==HEY_INT&&state.as.int_value==9);hey_value_release(state);atomic_store(&error_seen,error);
}
static void threaded(HeyActor *self,void *arg){
 int before=0;HeyRuntimeRecovery recovery;
 if(use_recovery)hey_runtime_recovery_push(&recovery);else before=hey_runtime_error_probe_begin();
 int error=0;
 if(use_recovery&&HEY_RUNTIME_RECOVERY_MARK(&recovery)){error=1;hey_runtime_recovery_pop(&recovery,1);}
 else{hey_actor_listener(self,arg);if(use_recovery)hey_runtime_recovery_pop(&recovery,0);else error=hey_runtime_error_probe_end(before);}
 atomic_store(&error_seen,error);atomic_store(&state_seen,1);
}
int main(int argc,char **argv){
 if(argc!=4)return 90;
 int bad=!strcmp(argv[2],"nul"),pooled=!strcmp(argv[1],"pooled");use_recovery=!strcmp(argv[3],"recovery");
 hey_runtime_init();
 HeyValue *seed=hey_llvm_int_value(123),*initial=hey_llvm_int_value(5);HeyValue *args[]={seed,initial};
 HeyValue *actor=pooled?hey_llvm_actor_spawn_pooled_values("checked",step,2,args):hey_llvm_actor_spawn_values("checked",threaded,1,args);
 hey_llvm_release_value_ptr(seed);hey_llvm_release_value_ptr(initial);
 HeyValue *message=hey_llvm_string_range_value(bad?"a\0b":"plain",bad?3:5);
 hey_llvm_actor_send_value_ptr(actor,message);hey_llvm_release_value_ptr(message);
 hey_llvm_actor_stop_value_ptr(actor);hey_llvm_actor_join_value_ptr(actor);hey_llvm_release_value_ptr(actor);
 int error=atomic_load(&error_seen),state=atomic_load(&state_seen);
 HeyValue stats=hey_allocations_value();char *json=hey_value_to_owned_cstr(stats);
 printf("ERROR %d STATE %d\nLEDGER %s\n",error,state,json);free(json);hey_value_release(stats);hey_runtime_shutdown();
 return error!=bad||!state;
}
