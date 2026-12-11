#include "counted_property_runtime.c"
#include "counted_property_symbols.h"
extern HeyValue *CALL_FIELD(HeyValue *), *CALL_NUL(HeyValue *);
extern HeyValue *CALL_KEY(HeyValue *,HeyValue *), *CALL_EFFECTS(HeyValue *,HeyValue *), *CALL_OWNED_FAILURE(HeyValue *,HeyValue *);
static int failed;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"property: %s\n",label);failed=1;}}
static void drop(HeyValue *v){hey_llvm_release_value_ptr(v);}
static void equal(HeyValue *v,HeyValue want,const char *label){check(v&&hey_value_equal_borrowed(*v,want),label);drop(v);hey_value_release(want);}
static void fault(HeyValue *value,HeyValue *selector,const char *message){
  HeyFrameCleanup *frames=hey_thread_errors.frames;
  unsigned long long s=property_sds_born-property_sds_dead,a=property_arrays_born-property_arrays_dead,o=property_objects_born-property_objects_dead,b=property_big_born-property_big_dead;
  HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(CALL_OWNED_FAILURE(value,selector));returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"first singular error");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"exact central diagnostic");check(hey_thread_errors.frames==frames,"frame restoration");
  check(property_sds_born-property_sds_dead==s,"failure SDS leak");check(property_arrays_born-property_arrays_dead==a,"failure array leak");check(property_objects_born-property_objects_dead==o,"failure map leak");check(property_big_born-property_big_dead==b,"failure BigInt leak");check(hey_display_rendering==0,"display scope survives failed fallback");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static HeyValue *never_called(HeyValue **args,long argc){(void)args;(void)argc;return hey_llvm_nil_value();}
int main(void){
  hey_runtime_init();
  HeyValue receiver=hey_string("a sufficiently long borrowed receiver that must survive failure");
  HeyValue unknown=hey_string("unknown_property_with_a_sufficiently_long_counted_selector");
  HeyValue invalid=hey_int(7),nil=hey_nil();
  HeyValue secret=hey_secret_new_builtin(hey_string("a sufficiently long secret owned payload"));
  HeyValue selectors[]={hey_string("count"),hey_string("keys"),hey_string("values"),hey_string("entries"),hey_string("to_i"),hey_string("to_f"),hey_string("to_json"),hey_string("json_canonical_text"),hey_string("to_s")};
  HeyJsonObject *secret_map=hey_json_object_new();hey_json_object_set_take(secret_map,"secret",hey_value_clone(secret));HeyValue secret_object=hey_json_value_take(secret_map);
  HeyJsonArray *calls=hey_json_array_new();hey_json_array_append_take(calls,hey_callable_direct("test",0,never_called));HeyValue callable_array=hey_json_array_value_take(calls);
  for(int n=0;n<30;n++){
    HeyJsonObject *object=hey_json_object_new();hey_json_object_set_take(object,"payload",hey_string("a long independent selected String after its map retires"));hey_json_object_set_take(object,"count",hey_nil());hey_json_object_set_take_range(object,"a\0b",3,hey_string_from_range("a counted\0result that is long",29));
    HeyValue value=hey_json_value_take(object),key=hey_string("payload"),nulkey=hey_string_from_range("a\0b",3);
    HeyValue *result=CALL_FIELD(&value);check(result&&result->kind==HEY_STRING,"source member result");drop(result);check(hey_json_find_value(object,"payload")->kind==HEY_STRING,"result retirement keeps receiver");
    equal(CALL_KEY(&value,&selectors[0]),hey_nil(),"own nil beats count fallback");equal(CALL_KEY(&value,&unknown),hey_nil(),"absent map key");
    for(int k=1;k<=3;k++){HeyValue *items=CALL_KEY(&value,&selectors[k]);check(items&&items->kind==HEY_ARRAY&&items->as.array_value->count==3,"owned fallback collection result");drop(items);}
    HeyValue missing_nul=hey_string_from_range("payload\0suffix",14);equal(CALL_KEY(&value,&missing_nul),hey_nil(),"NUL selector cannot truncate to an own key");hey_value_release(missing_nul);
    HeyValue stale=hey_compiler_node_borrow_handle_create(hey_nil(),&value);hey_value_release(stale);fault(&stale,&key,"not a receiver accessor");

    equal(CALL_NUL(&value),hey_string_from_range("a counted\0result that is long",29),"source decoded NUL selector");equal(CALL_KEY(&value,&nulkey),hey_string_from_range("a counted\0result that is long",29),"dynamic counted selector");
    HeyValue borrowed=hey_compiler_node_borrow_handle_create(hey_nil(),&value),borrowed_key=hey_compiler_node_borrow_handle_create(hey_nil(),&key);
    result=CALL_KEY(&borrowed,&borrowed_key);check(result&&result->kind==HEY_STRING,"borrowed handle member");drop(result);check(hey_compiler_node_borrow_handle_value(&borrowed)==&value,"borrow handle survives");hey_value_release(borrowed);hey_value_release(borrowed_key);
    result=CALL_FIELD(&value);hey_value_release(value);equal(result,hey_string("a long independent selected String after its map retires"),"result survives receiver retirement");hey_value_release(key);hey_value_release(nulkey);
    HeyValue counted=hey_string_from_range("a\0b",3);equal(CALL_KEY(&counted,&selectors[0]),hey_int(3),"counted String fallback");hey_value_release(counted);
    fault(&unknown,&unknown,"not a receiver accessor");    fault(&receiver,&unknown,"not a receiver accessor");fault(&receiver,&invalid,"name must be a string");fault(&nil,&unknown,"not a receiver accessor");fault(NULL,&unknown,"not a receiver accessor");fault(&receiver,NULL,"name must be a string");
    fault(&secret,&selectors[0],"len expects");fault(&receiver,&selectors[1],"keys expects");fault(&receiver,&selectors[2],"values expects");fault(&receiver,&selectors[3],"entries expects");fault(&receiver,&selectors[4],"integer");fault(&receiver,&selectors[5],"finite number");fault(&secret,&selectors[6],"refuses a Secret");fault(&secret_object,&selectors[7],"refuses a Secret");
  }
  HeyValue decimal=hey_string("922337203685477580812345678901234567890"), expected=hey_nil();
  check(hey_bigint_parse_decimal(hey_string_value_data(&decimal),hey_string_length(&decimal),&expected),"unbounded expected Int");
  HeyValue *converted=CALL_KEY(&decimal,&selectors[4]);hey_value_release(decimal);equal(converted,expected,"strict Int fallback stays unbounded after input retirement");
  equal(CALL_EFFECTS(&receiver,&selectors[0]),hey_int((long)hey_string_length(&receiver)),"left-to-right once effects");
  fault(&callable_array,&selectors[8],"JSON cannot encode a function");fault(&secret,&selectors[6],"refuses a Secret");
  hey_value_release(callable_array);hey_value_release(secret_object);hey_value_release(secret);hey_value_release(receiver);hey_value_release(unknown);for(size_t i=0;i<sizeof selectors/sizeof selectors[0];i++)hey_value_release(selectors[i]);
  hey_runtime_shutdown();
  check(property_sds_born==property_sds_dead,"SDS lifetime balance");check(property_arrays_born==property_arrays_dead,"array lifetime balance");check(property_objects_born==property_objects_dead,"map lifetime balance");check(property_big_born==property_big_dead,"BigInt lifetime balance");
  printf("property %s SDS=%llu/%llu arrays=%llu/%llu maps=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",property_sds_born,property_sds_dead,property_arrays_born,property_arrays_dead,property_objects_born,property_objects_dead,property_big_born,property_big_dead);return failed?91:0;
}
