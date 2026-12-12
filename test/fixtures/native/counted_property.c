#include "counted_property_runtime.c"
#include "counted_property_symbols.h"
extern JytValue *CALL_FIELD(JytValue *), *CALL_NUL(JytValue *);
extern JytValue *CALL_KEY(JytValue *,JytValue *), *CALL_EFFECTS(JytValue *,JytValue *), *CALL_OWNED_FAILURE(JytValue *,JytValue *);
static int failed;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"property: %s\n",label);failed=1;}}
static void drop(JytValue *v){jyt_llvm_release_value_ptr(v);}
static void equal(JytValue *v,JytValue want,const char *label){check(v&&jyt_value_equal_borrowed(*v,want),label);drop(v);jyt_value_release(want);}
static void fault(JytValue *value,JytValue *selector,const char *message){
  JytFrameCleanup *frames=jyt_thread_errors.frames;
  unsigned long long s=property_sds_born-property_sds_dead,a=property_arrays_born-property_arrays_dead,o=property_objects_born-property_objects_dead,b=property_big_born-property_big_dead;
  JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(CALL_OWNED_FAILURE(value,selector));returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"first singular error");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"exact central diagnostic");check(jyt_thread_errors.frames==frames,"frame restoration");
  check(property_sds_born-property_sds_dead==s,"failure SDS leak");check(property_arrays_born-property_arrays_dead==a,"failure array leak");check(property_objects_born-property_objects_dead==o,"failure map leak");check(property_big_born-property_big_dead==b,"failure BigInt leak");check(jyt_display_rendering==0,"display scope survives failed fallback");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static JytValue *never_called(JytValue **args,long argc){(void)args;(void)argc;return jyt_llvm_nil_value();}
int main(void){
  jyt_runtime_init();
  JytValue receiver=jyt_string("a sufficiently long borrowed receiver that must survive failure");
  JytValue unknown=jyt_string("unknown_property_with_a_sufficiently_long_counted_selector");
  JytValue invalid=jyt_int(7),nil=jyt_nil();
  JytValue secret=jyt_secret_new_builtin(jyt_string("a sufficiently long secret owned payload"));
  JytValue selectors[]={jyt_string("count"),jyt_string("keys"),jyt_string("values"),jyt_string("entries"),jyt_string("to_i"),jyt_string("to_f"),jyt_string("to_json"),jyt_string("json_canonical_text"),jyt_string("to_s")};
  JytJsonObject *secret_map=jyt_json_object_new();jyt_json_object_set_take(secret_map,"secret",jyt_value_clone(secret));JytValue secret_object=jyt_json_value_take(secret_map);
  JytJsonArray *calls=jyt_json_array_new();jyt_json_array_append_take(calls,jyt_callable_direct("test",0,never_called));JytValue callable_array=jyt_json_array_value_take(calls);
  for(int n=0;n<30;n++){
    JytJsonObject *object=jyt_json_object_new();jyt_json_object_set_take(object,"payload",jyt_string("a long independent selected String after its map retires"));jyt_json_object_set_take(object,"count",jyt_nil());jyt_json_object_set_take_range(object,"a\0b",3,jyt_string_from_range("a counted\0result that is long",29));
    JytValue value=jyt_json_value_take(object),key=jyt_string("payload"),nulkey=jyt_string_from_range("a\0b",3);
    JytValue *result=CALL_FIELD(&value);check(result&&result->kind==JYT_STRING,"source member result");drop(result);check(jyt_json_find_value(object,"payload")->kind==JYT_STRING,"result retirement keeps receiver");
    equal(CALL_KEY(&value,&selectors[0]),jyt_nil(),"own nil beats count fallback");equal(CALL_KEY(&value,&unknown),jyt_nil(),"absent map key");
    for(int k=1;k<=3;k++){JytValue *items=CALL_KEY(&value,&selectors[k]);check(items&&items->kind==JYT_ARRAY&&items->as.array_value->count==3,"owned fallback collection result");drop(items);}
    JytValue missing_nul=jyt_string_from_range("payload\0suffix",14);equal(CALL_KEY(&value,&missing_nul),jyt_nil(),"NUL selector cannot truncate to an own key");jyt_value_release(missing_nul);
    JytValue stale=hey_compiler_node_borrow_handle_create(jyt_nil(),&value);jyt_value_release(stale);fault(&stale,&key,"not a receiver accessor");

    equal(CALL_NUL(&value),jyt_string_from_range("a counted\0result that is long",29),"source decoded NUL selector");equal(CALL_KEY(&value,&nulkey),jyt_string_from_range("a counted\0result that is long",29),"dynamic counted selector");
    JytValue borrowed=hey_compiler_node_borrow_handle_create(jyt_nil(),&value),borrowed_key=hey_compiler_node_borrow_handle_create(jyt_nil(),&key);
    result=CALL_KEY(&borrowed,&borrowed_key);check(result&&result->kind==JYT_STRING,"borrowed handle member");drop(result);check(hey_compiler_node_borrow_handle_value(&borrowed)==&value,"borrow handle survives");jyt_value_release(borrowed);jyt_value_release(borrowed_key);
    result=CALL_FIELD(&value);jyt_value_release(value);equal(result,jyt_string("a long independent selected String after its map retires"),"result survives receiver retirement");jyt_value_release(key);jyt_value_release(nulkey);
    JytValue counted=jyt_string_from_range("a\0b",3);equal(CALL_KEY(&counted,&selectors[0]),jyt_int(3),"counted String fallback");jyt_value_release(counted);
    fault(&unknown,&unknown,"not a receiver accessor");    fault(&receiver,&unknown,"not a receiver accessor");fault(&receiver,&invalid,"name must be a string");fault(&nil,&unknown,"not a receiver accessor");fault(NULL,&unknown,"not a receiver accessor");fault(&receiver,NULL,"name must be a string");
    fault(&secret,&selectors[0],"len expects");fault(&receiver,&selectors[1],"keys expects");fault(&receiver,&selectors[2],"values expects");fault(&receiver,&selectors[3],"entries expects");fault(&receiver,&selectors[4],"integer");fault(&receiver,&selectors[5],"finite number");fault(&secret,&selectors[6],"refuses a Secret");fault(&secret_object,&selectors[7],"refuses a Secret");
  }
  JytValue decimal=jyt_string("922337203685477580812345678901234567890"), expected=jyt_nil();
  check(jyt_bigint_parse_decimal(jyt_string_value_data(&decimal),jyt_string_length(&decimal),&expected),"unbounded expected Int");
  JytValue *converted=CALL_KEY(&decimal,&selectors[4]);jyt_value_release(decimal);equal(converted,expected,"strict Int fallback stays unbounded after input retirement");
  equal(CALL_EFFECTS(&receiver,&selectors[0]),jyt_int((long)jyt_string_length(&receiver)),"left-to-right once effects");
  fault(&callable_array,&selectors[8],"JSON cannot encode a function");fault(&secret,&selectors[6],"refuses a Secret");
  jyt_value_release(callable_array);jyt_value_release(secret_object);jyt_value_release(secret);jyt_value_release(receiver);jyt_value_release(unknown);for(size_t i=0;i<sizeof selectors/sizeof selectors[0];i++)jyt_value_release(selectors[i]);
  jyt_runtime_shutdown();
  check(property_sds_born==property_sds_dead,"SDS lifetime balance");check(property_arrays_born==property_arrays_dead,"array lifetime balance");check(property_objects_born==property_objects_dead,"map lifetime balance");check(property_big_born==property_big_dead,"BigInt lifetime balance");
  printf("property %s SDS=%llu/%llu arrays=%llu/%llu maps=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",property_sds_born,property_sds_dead,property_arrays_born,property_arrays_dead,property_objects_born,property_objects_dead,property_big_born,property_big_dead);return failed?91:0;
}
