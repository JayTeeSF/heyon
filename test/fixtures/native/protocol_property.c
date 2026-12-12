#include "protocol_property_runtime.c"
#include "protocol_property_symbols.h"
extern JytValue *CALL_LENGTH(JytValue *), *CALL_TYPE(JytValue *), *CALL_VALUES(JytValue *), *CALL_TO_I(JytValue *), *CALL_EFFECT(JytValue *), *CALL_FAILURE(JytValue *), *CALL_SCALARS(void);
static int failed;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"protocol property: %s\n",label);failed=1;}}
static void drop(JytValue *v){jyt_llvm_release_value_ptr(v);}
static void equal(JytValue *actual,JytValue expected,const char *label){check(actual&&jyt_value_equal_borrowed(*actual,expected),label);drop(actual);jyt_value_release(expected);}
static void fault(JytValue *value){
  JytFrameCleanup *frames=jyt_thread_errors.frames;
  unsigned long long s=protocol_sds_born-protocol_sds_dead,b=protocol_big_born-protocol_big_dead;
  JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(CALL_FAILURE(value));returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"one central failure");
  check(strcmp(jyt_runtime_last_error_message(),"len expects a JSON object, JSON array, string, or bytes")==0,"exact first diagnostic");
  check(jyt_thread_errors.frames==frames,"caller frame restored");
  check(protocol_sds_born-protocol_sds_dead==s,"failure backing balance");
  check(protocol_big_born-protocol_big_dead==b,"failure BigInt balance");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
  jyt_runtime_init();
  JytValue text=jyt_string_from_range("a\0b",3),secret=jyt_secret_new_builtin(jyt_string("secret with a long owned backing kept live through calls"));
  JytValue huge=jyt_string("922337203685477580812345");
  for(int n=0;n<200;n++){
    JytJsonObject *object=jyt_json_object_new();
    jyt_json_object_set_take(object,"length",jyt_nil());
    jyt_json_object_set_take(object,"type",jyt_string("own type key wins and its independent long backing survives"));
    JytValue map=jyt_json_value_take(object);
    equal(CALL_LENGTH(&map),jyt_nil(),"present nil beats computed length");
    JytValue *selected=CALL_TYPE(&map);check(jyt_json_find_value(object,"type")->kind==JYT_STRING,"result borrow keeps receiver");
    JytValue *values=CALL_VALUES(&map);check(values&&values->kind==JYT_ARRAY&&values->as.array_value->count==2,"computed values owner");drop(values);
    jyt_value_release(map);
    equal(selected,jyt_string("own type key wins and its independent long backing survives"),"result survives receiver retirement");
    equal(CALL_LENGTH(&text),jyt_int(3),"counted NUL String");
    JytValue node=hey_compiler_node_borrow_handle_create(jyt_nil(),&text);
    equal(CALL_LENGTH(&node),jyt_int(3),"compiler-node borrowed peek");
    check(hey_compiler_node_borrow_handle_value(&node)==&text,"borrowed handle preserved");jyt_value_release(node);
    JytValue expected=jyt_nil();check(jyt_bigint_parse_decimal(jyt_string_value_data(&huge),jyt_string_length(&huge),&expected),"independent BigInt expected");
    equal(CALL_TO_I(&huge),expected,"protocol Int stays unbounded");
    fault(&secret);
  }
  equal(CALL_EFFECT(&text),jyt_int(3),"single receiver effect");
  JytValue *scalars=CALL_SCALARS();
  check(scalars&&scalars->kind==JYT_ARRAY&&scalars->as.array_value->count==4,"scalar protocol array");
  if(scalars&&scalars->kind==JYT_ARRAY&&scalars->as.array_value->count==4){
    JytValue *v=scalars->as.array_value->values;JytValue integer=jyt_string("integer"),seven=jyt_string("7"),big=jyt_nil();
    check(jyt_value_equal_borrowed(v[0],jyt_int(3)),"static String length result");
    check(jyt_value_equal_borrowed(v[1],integer)&&jyt_value_equal_borrowed(v[2],seven),"static String protocol result");
    check(jyt_bigint_parse_decimal(jyt_string_value_data(&huge),jyt_string_length(&huge),&big)&&jyt_value_equal_borrowed(v[3],big),"static unbounded Int result");
    jyt_value_release(integer);jyt_value_release(seven);jyt_value_release(big);
  }
  drop(scalars);jyt_value_release(text);jyt_value_release(secret);jyt_value_release(huge);
  jyt_runtime_shutdown();
  check(protocol_sds_born>0&&protocol_sds_born==protocol_sds_dead,"SDS births/final retirements");
  check(protocol_big_born>0&&protocol_big_born==protocol_big_dead,"BigInt births/final retirements");
  printf("protocol %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",protocol_sds_born,protocol_sds_dead,protocol_big_born,protocol_big_dead);
  return failed?91:0;
}
