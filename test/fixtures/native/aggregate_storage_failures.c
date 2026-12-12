#include "../../../runtime/jyt_runtime_bundle.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *scenario;
static JytValue owner;
static int64_t exercise(void) {
  JytValue *prefix=NULL,*field=NULL,*key=NULL,*alias=NULL;
  void *slots[]={&prefix,&field,&key,&alias};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"vvvv",4);
  int map=strstr(scenario,"map")!=NULL;
  prefix=map?jyt_llvm_json_object_literal_seed_value(2):jyt_llvm_json_array_literal_seed_value(2);
  if(strstr(scenario,"indexed")){jyt_llvm_release_value_ptr(prefix);prefix=jyt_llvm_box_value(jyt_json_push(jyt_json_empty_array(),jyt_nil()));}
  if(strstr(scenario,"alias"))alias=jyt_llvm_box_value(jyt_value_clone(*prefix));
  key=jyt_llvm_box_value(strstr(scenario,"indexed")?jyt_int(0):strstr(scenario,"bad-key")?jyt_bool(1):jyt_string_from_range("\xffkey",4));
  if(strstr(scenario,"borrow")){
    owner=jyt_string("borrowed compiler field owner is long enough for a heap backing");
    field=jyt_llvm_box_value(hey_compiler_node_borrow_handle_create(owner,&owner));
  }else field=jyt_llvm_box_value(jyt_string("ordinary owned field is long enough for a heap backing"));
  if(strstr(scenario,"indexed")){
    if(strstr(scenario,"readonly")){JytValue *result=jyt_llvm_json_put_value(prefix,key,field);jyt_llvm_release_value_ptr(result);}
    else if(strstr(scenario,"direct")){JytValue incoming=*prefix;jyt_box_store(prefix,jyt_nil());jyt_box_store(prefix,jyt_json_put(incoming,jyt_int(0),jyt_value_clone(*field)));}
    else prefix=jyt_llvm_json_put_value_owned(prefix,key,field);
  }else if(strstr(scenario,"kernel")){
    jyt_json_object_set_take_range(prefix->as.json_value,"field",5,jyt_value_clone(*field));
  }else if(strstr(scenario,"direct")){
    JytValue incoming=*prefix;jyt_box_store(prefix,jyt_nil());
    JytValue item=jyt_value_clone(*field);
    JytValue result=map?jyt_json_put(incoming,jyt_value_clone(*key),item):jyt_json_push(incoming,item);
    jyt_box_store(prefix,result);
  }else if(map)prefix=jyt_llvm_json_put_value_owned(prefix,key,strstr(scenario,"self")?prefix:field);
  else prefix=jyt_llvm_json_push_value_owned(prefix,strstr(scenario,"self")?prefix:field);
  if(strstr(scenario,"borrow")||strstr(scenario,"bad-key"))abort();
  if(map){if(prefix->kind!=JYT_JSON||prefix->as.json_value->count!=1)abort();}
  else if(prefix->kind!=JYT_ARRAY||prefix->as.array_value->count!=1)abort();
  if(alias && (map?alias->as.json_value->count:alias->as.array_value->count)!=0)abort();
  jyt_frame_cleanup_pop(&frame);
  jyt_llvm_release_value_ptr(alias);jyt_llvm_release_value_ptr(key);jyt_llvm_release_value_ptr(field);jyt_llvm_release_value_ptr(prefix);return 0;
}
static int64_t restored(void){JytValue v=jyt_json_push(jyt_json_empty_array(),jyt_string("after failure owns a String"));jyt_value_release(v);return 0;}
int main(int argc,char **argv){if(argc!=2)return 4;scenario=argv[1];jyt_runtime_init();jyt_runtime_error_silence_push();int status=(int)jyt_runtime_run_entry(exercise);jyt_runtime_error_silence_pop();int fail=strstr(scenario,"borrow")||strstr(scenario,"bad-key");const char *message=jyt_runtime_last_error_message();if(fail && (!message||!strstr(message,strstr(scenario,"bad-key")?"Map key":"compiler-node borrow")))return 5;if(jyt_runtime_run_entry(restored)!=0)return 6;jyt_runtime_shutdown();return status==(fail?70:0)?0:3;}
