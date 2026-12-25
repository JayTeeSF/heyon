#include "../../../runtime/hey_runtime_bundle.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *scenario;
static HeyValue owner;
static int64_t exercise(void) {
  HeyValue *prefix=NULL,*field=NULL,*key=NULL,*alias=NULL;
  void *slots[]={&prefix,&field,&key,&alias};HeyFrameCleanup frame;hey_frame_cleanup_push(&frame,slots,"vvvv",4);
  int map=strstr(scenario,"map")!=NULL;
  prefix=map?hey_llvm_json_object_literal_seed_value(2):hey_llvm_json_array_literal_seed_value(2);
  if(strstr(scenario,"indexed")){hey_llvm_release_value_ptr(prefix);prefix=hey_llvm_box_value(hey_json_push(hey_json_empty_array(),hey_nil()));}
  if(strstr(scenario,"alias"))alias=hey_llvm_box_value(hey_value_clone(*prefix));
  key=hey_llvm_box_value(strstr(scenario,"indexed")?hey_int(0):strstr(scenario,"bad-key")?hey_bool(1):hey_string_from_range("\xffkey",4));
  if(strstr(scenario,"borrow")){
    owner=hey_string("borrowed compiler field owner is long enough for a heap backing");
    field=hey_llvm_box_value(hey_compiler_node_borrow_handle_create(owner,&owner));
  }else field=hey_llvm_box_value(hey_string("ordinary owned field is long enough for a heap backing"));
  if(strstr(scenario,"indexed")){
    if(strstr(scenario,"readonly")){HeyValue *result=hey_llvm_json_put_value(prefix,key,field);hey_llvm_release_value_ptr(result);}
    else if(strstr(scenario,"direct")){HeyValue incoming=*prefix;hey_box_store(prefix,hey_nil());hey_box_store(prefix,hey_json_put(incoming,hey_int(0),hey_value_clone(*field)));}
    else prefix=hey_llvm_json_put_value_owned(prefix,key,field);
  }else if(strstr(scenario,"kernel")){
    hey_json_object_set_take_range(prefix->as.json_value,"field",5,hey_value_clone(*field));
  }else if(strstr(scenario,"direct")){
    HeyValue incoming=*prefix;hey_box_store(prefix,hey_nil());
    HeyValue item=hey_value_clone(*field);
    HeyValue result=map?hey_json_put(incoming,hey_value_clone(*key),item):hey_json_push(incoming,item);
    hey_box_store(prefix,result);
  }else if(map)prefix=hey_llvm_json_put_value_owned(prefix,key,strstr(scenario,"self")?prefix:field);
  else prefix=hey_llvm_json_push_value_owned(prefix,strstr(scenario,"self")?prefix:field);
  if(strstr(scenario,"borrow")||strstr(scenario,"bad-key"))abort();
  if(map){if(prefix->kind!=HEY_JSON||prefix->as.json_value->count!=1)abort();}
  else if(prefix->kind!=HEY_ARRAY||prefix->as.array_value->count!=1)abort();
  if(alias && (map?alias->as.json_value->count:alias->as.array_value->count)!=0)abort();
  hey_frame_cleanup_pop(&frame);
  hey_llvm_release_value_ptr(alias);hey_llvm_release_value_ptr(key);hey_llvm_release_value_ptr(field);hey_llvm_release_value_ptr(prefix);return 0;
}
static int64_t restored(void){HeyValue v=hey_json_push(hey_json_empty_array(),hey_string("after failure owns a String"));hey_value_release(v);return 0;}
int main(int argc,char **argv){if(argc!=2)return 4;scenario=argv[1];hey_runtime_init();hey_runtime_error_silence_push();int status=(int)hey_runtime_run_entry(exercise);hey_runtime_error_silence_pop();int fail=strstr(scenario,"borrow")||strstr(scenario,"bad-key");const char *message=hey_runtime_last_error_message();if(fail && (!message||!strstr(message,strstr(scenario,"bad-key")?"Map key":"compiler-node borrow")))return 5;if(hey_runtime_run_entry(restored)!=0)return 6;hey_runtime_shutdown();return status==(fail?70:0)?0:3;}
