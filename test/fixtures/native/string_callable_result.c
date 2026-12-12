#include "string_callable_result_runtime.c"
#include "string_callable_result_symbols.h"
extern JytValue *ZERO_INVOKE(void);
extern JytValue *STRING_INVOKE(JytValue*), *IDENTITY_INVOKE(JytValue*), *IMPORTED_INVOKE(JytValue*), *EMPTY_INVOKE(JytValue*), *NUL_INVOKE(JytValue*), *FAILED_INVOKE(JytValue*), *MAPPED_STRINGS(JytValue*);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"String callable: %s\n",why);failed=1;}}
static void text_is(const JytValue *value,const char *bytes,size_t size){check(value&&value->kind==JYT_STRING&&jyt_string_length(value)==size&&!memcmp(jyt_string_value_data(value),bytes,size),"counted result bytes");}
static void typed_result(JytValue *value,int imported){
 const char *prefix=imported?"imported owned callback/":"owned counted String callback result UTF8 é/";
 JytValue type=jyt_type(jyt_value_clone(*value));char expected[256];size_t a=strlen(prefix),b=jyt_string_length(&type);memcpy(expected,prefix,a);memcpy(expected+a,jyt_string_value_data(&type),b);
 unsigned long long effects=ref_effects;JytValue *result=imported?IMPORTED_INVOKE(value):STRING_INVOKE(value);text_is(result,expected,a+b);check(ref_effects==effects+(imported?0:1),"callback effect occurs exactly once");jyt_llvm_release_value_ptr(result);jyt_value_release(type);
}
static void fault(JytValue *value,int arithmetic){
 JytFrameCleanup *before=jyt_thread_errors.frames;unsigned long long s=ref_sds_born-ref_sds_dead,c=ref_callable_born-ref_callable_dead;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *result=arithmetic?FAILED_INVOKE(value):IDENTITY_INVOKE(value);if(result)jyt_llvm_release_value_ptr(result);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"one managed first failure");check(strstr(jyt_runtime_last_error_message(),arithmetic?"arithmetic: / by zero":"String")!=NULL,"strict original diagnostic");check(jyt_thread_errors.frames==before,"managed failure restores frames");check(ref_sds_born-ref_sds_dead==s&&ref_callable_born-ref_callable_dead==c,"failure retires String and callable prefix");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void finish(void){check(ref_sds_born==ref_sds_dead,"all String backing credits retired");check(ref_callable_born==ref_callable_dead,"all callable credits retired");printf("String callable %s SDS=%llu/%llu Callable=%llu/%llu Effects=%llu\n",failed?"FAIL":"PASS",ref_sds_born,ref_sds_dead,ref_callable_born,ref_callable_dead,ref_effects);if(failed)_Exit(91);}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);jyt_runtime_init();char long_data[4096];for(size_t i=0;i<sizeof long_data;i++)long_data[i]=(char)('a'+i%26);long_data[257]=0;
 JytValue values[]={jyt_string(""),jyt_string("short"),jyt_string_from_range("UTF8 é\0tail",12),jyt_string_from_range(long_data,sizeof long_data),jyt_int(7),jyt_bool(1),jyt_nil()};
 for(size_t i=0;i<sizeof values/sizeof values[0];i++){typed_result(&values[i],0);typed_result(&values[i],1);JytValue *result=EMPTY_INVOKE(&values[i]);text_is(result,"",0);jyt_llvm_release_value_ptr(result);result=NUL_INVOKE(&values[i]);text_is(result,"owned\0counted result",20);jyt_llvm_release_value_ptr(result);}
 for(size_t i=0;i<4;i++){JytValue original=jyt_value_clone(values[i]),alias=jyt_value_clone(original);JytValue *result=IDENTITY_INVOKE(&original);jyt_value_release(original);text_is(result,jyt_string_value_data(&alias),jyt_string_length(&alias));jyt_llvm_release_value_ptr(result);check(jyt_value_equal_borrowed(alias,values[i]),"input alias survives owned result");jyt_value_release(alias);}
 JytValue *result=ZERO_INVOKE();text_is(result,"zero/nil",8);jyt_llvm_release_value_ptr(result);
 JytValue handle=hey_compiler_node_borrow_handle_create(jyt_value_clone(values[3]),&values[3]);unsigned long long promotions=atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed);typed_result(&handle,0);typed_result(&handle,1);result=IDENTITY_INVOKE(&handle);text_is(result,jyt_string_value_data(&values[3]),jyt_string_length(&values[3]));jyt_llvm_release_value_ptr(result);check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"existing checked String view does not promote the compiler handle");jyt_value_release(handle);
 fault(&values[4],0);fault(&values[3],1);
 JytValue entries[]={jyt_value_clone(values[1]),jyt_value_clone(values[4]),jyt_value_clone(values[5])};JytValue list=jyt_json_array_new_values(3,entries);unsigned long long effects=ref_effects;result=MAPPED_STRINGS(&list);check(ref_effects==effects+3,"Collections.map callback runs once per input");
 for(long i=0;i<3;i++){JytValue item=jyt_json_get(jyt_value_clone(*result),jyt_int(i));const char *kind=i==0?"string":i==1?"integer":"boolean";char expected[256];snprintf(expected,sizeof expected,"owned counted String callback result UTF8 é/%s",kind);text_is(&item,expected,strlen(expected));jyt_value_release(item);}jyt_llvm_release_value_ptr(result);jyt_value_release(list);
 list=jyt_json_array_new_values(0,NULL);effects=ref_effects;result=MAPPED_STRINGS(&list);check(result&&result->kind==JYT_ARRAY&&ref_effects==effects,"empty map has no callback effects");jyt_llvm_release_value_ptr(result);jyt_value_release(list);
 for(size_t i=0;i<sizeof values/sizeof values[0];i++)jyt_value_release(values[i]);
 unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),dead=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==dead,"pre-main boxes balanced");fprintf(stderr,"STRING_CALLABLE_PREMAIN_BOXES %llu %llu\n",made,dead);check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_begins,memory_order_relaxed)==atomic_load_explicit(&jyt_alloc_stats.node_borrow_ends,memory_order_relaxed),"all pre-main borrow handles retired");
}
