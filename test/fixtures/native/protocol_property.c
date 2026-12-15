#include "protocol_property_runtime.c"
#include "protocol_property_symbols.h"
extern HeyValue *CALL_LENGTH(HeyValue *), *CALL_TYPE(HeyValue *), *CALL_VALUES(HeyValue *), *CALL_TO_I(HeyValue *), *CALL_EFFECT(HeyValue *), *CALL_FAILURE(HeyValue *), *CALL_SCALARS(void);
static int failed;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"protocol property: %s\n",label);failed=1;}}
static void drop(HeyValue *v){hey_llvm_release_value_ptr(v);}
static void equal(HeyValue *actual,HeyValue expected,const char *label){check(actual&&hey_value_equal_borrowed(*actual,expected),label);drop(actual);hey_value_release(expected);}
static void fault(HeyValue *value){
  HeyFrameCleanup *frames=hey_thread_errors.frames;
  unsigned long long s=protocol_sds_born-protocol_sds_dead,b=protocol_big_born-protocol_big_dead;
  HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(CALL_FAILURE(value));returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"one central failure");
  check(strcmp(hey_runtime_last_error_message(),"len expects a JSON object, JSON array, string, or bytes")==0,"exact first diagnostic");
  check(hey_thread_errors.frames==frames,"caller frame restored");
  check(protocol_sds_born-protocol_sds_dead==s,"failure backing balance");
  check(protocol_big_born-protocol_big_dead==b,"failure BigInt balance");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
  hey_runtime_init();
  HeyValue text=hey_string_from_range("a\0b",3),secret=hey_secret_new_builtin(hey_string("secret with a long owned backing kept live through calls"));
  HeyValue huge=hey_string("922337203685477580812345");
  for(int n=0;n<200;n++){
    HeyJsonObject *object=hey_json_object_new();
    hey_json_object_set_take(object,"length",hey_nil());
    hey_json_object_set_take(object,"type",hey_string("own type key wins and its independent long backing survives"));
    HeyValue map=hey_json_value_take(object);
    equal(CALL_LENGTH(&map),hey_nil(),"present nil beats computed length");
    HeyValue *selected=CALL_TYPE(&map);check(hey_json_find_value(object,"type")->kind==HEY_STRING,"result borrow keeps receiver");
    HeyValue *values=CALL_VALUES(&map);check(values&&values->kind==HEY_ARRAY&&values->as.array_value->count==2,"computed values owner");drop(values);
    hey_value_release(map);
    equal(selected,hey_string("own type key wins and its independent long backing survives"),"result survives receiver retirement");
    equal(CALL_LENGTH(&text),hey_int(3),"counted NUL String");
    HeyValue node=hey_compiler_node_borrow_handle_create(hey_nil(),&text);
    equal(CALL_LENGTH(&node),hey_int(3),"compiler-node borrowed peek");
    check(hey_compiler_node_borrow_handle_value(&node)==&text,"borrowed handle preserved");hey_value_release(node);
    HeyValue expected=hey_nil();check(hey_bigint_parse_decimal(hey_string_value_data(&huge),hey_string_length(&huge),&expected),"independent BigInt expected");
    equal(CALL_TO_I(&huge),expected,"protocol Int stays unbounded");
    fault(&secret);
  }
  equal(CALL_EFFECT(&text),hey_int(3),"single receiver effect");
  HeyValue *scalars=CALL_SCALARS();
  check(scalars&&scalars->kind==HEY_ARRAY&&scalars->as.array_value->count==4,"scalar protocol array");
  if(scalars&&scalars->kind==HEY_ARRAY&&scalars->as.array_value->count==4){
    HeyValue *v=scalars->as.array_value->values;HeyValue integer=hey_string("integer"),seven=hey_string("7"),big=hey_nil();
    check(hey_value_equal_borrowed(v[0],hey_int(3)),"static String length result");
    check(hey_value_equal_borrowed(v[1],integer)&&hey_value_equal_borrowed(v[2],seven),"static String protocol result");
    check(hey_bigint_parse_decimal(hey_string_value_data(&huge),hey_string_length(&huge),&big)&&hey_value_equal_borrowed(v[3],big),"static unbounded Int result");
    hey_value_release(integer);hey_value_release(seven);hey_value_release(big);
  }
  drop(scalars);hey_value_release(text);hey_value_release(secret);hey_value_release(huge);
  hey_runtime_shutdown();
  check(protocol_sds_born>0&&protocol_sds_born==protocol_sds_dead,"SDS births/final retirements");
  check(protocol_big_born>0&&protocol_big_born==protocol_big_dead,"BigInt births/final retirements");
  printf("protocol %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",protocol_sds_born,protocol_sds_dead,protocol_big_born,protocol_big_dead);
  return failed?91:0;
}
