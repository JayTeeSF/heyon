/* Include the ordinary runtime owner to inspect storage, not duplicate JSON. */
#include "../../../runtime/hey_runtime_bundle.c"
static int failed, checks;
static void check(int yes,const char *why){checks++;if(!yes){failed=1;fprintf(stderr,"compact decode: %s\n",why);}}
static void data_equal(const HeyValue *v,const char *wanted){char *s=hey_json_owned_text_mode(*v,0);check(strcmp(s,wanted)==0,"data bytes preserved");free(s);}

static HeyJsonObject *compact_object_seed(size_t capacity) {
  if (hey_region_current() && capacity > 0 && capacity <= 64) {
    HeyJsonObject *o = (HeyJsonObject *)hey_region_carve_object(sizeof(HeyJsonObject) + capacity * sizeof(HeyJsonPair));
    o->refs = 1;
    o->count = 0;
    o->capacity = (uint32_t)capacity;
    o->shape_id = hey_empty_object_shape_id();
    o->entries = (HeyJsonPair *)(void *)(o + 1);
    o->index = NULL;
    o->keys_borrowed = 0;
    o->in_region = 1;
    return o;
  }
  if (capacity > 0 && capacity <= (HEY_SMALL_MAX_BYTES - sizeof(HeyJsonObject)) / sizeof(HeyJsonPair)) {
    size_t bytes = sizeof(HeyJsonObject) + capacity * sizeof(HeyJsonPair);
    HeyJsonObject *o = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
    o->refs = 1;
    o->count = 0;
    o->capacity = (uint32_t)capacity;
    o->shape_id = hey_empty_object_shape_id();
    o->entries = (HeyJsonPair *)(void *)(o + 1);
    o->index = NULL;
    o->keys_borrowed = 0;
    o->in_region = 0;
    return o;
  }
  HeyJsonObject *o = hey_json_object_new();
  if (capacity > 0) hey_json_object_reserve_exact(o, capacity);
  return o;
}

static HeyValue build_compact_object(size_t count) {
  HeyJsonObject *o = compact_object_seed(count);
  for (size_t i = 0; i < count; i++) {
    char key[40];
    int klen = snprintf(key, sizeof(key), "key_%zu", i);
    hey_json_object_set_take_range(o, key, (size_t)klen, hey_int((long)i));
  }
  return hey_json_value_take(o);
}

static HeyValue build_compact_array(size_t count) {
  HeyValue *box = hey_llvm_json_array_literal_seed_value((long)count);
  HeyValue v = hey_runtime_take_boxed_value(box, hey_nil());
  HeyJsonArray *a = v.as.array_value;
  for (size_t i = 0; i < count; i++) {
    hey_json_array_append_take(a, hey_int((long)i));
  }
  return v;
}

static void object_case(size_t count,int region){
 char text[32768];size_t at=0;at+=(size_t)snprintf(text+at,sizeof(text)-at,"{");
 for(size_t i=0;i<count;i++)at+=(size_t)snprintf(text+at,sizeof(text)-at,"%s\"key_%zu\":%zu",i?",":"",i,i);
 snprintf(text+at,sizeof(text)-at,"}");
 void *scope=region?hey_region_push():NULL;
 HeyValue v=build_compact_object(count);HeyJsonObject *o=v.as.json_value;
 check(v.kind==HEY_JSON&&o->count==count,"object entry count");
 check(o->capacity==count,"finished object retains no geometric slack");
 if(count&&!region&&count<=(HEY_SMALL_MAX_BYTES-sizeof(*o))/sizeof(HeyJsonPair))check(hey_json_object_entries_inline(o),"small parsed object owns one inline block");
 if(region)check(o->in_region,"object region provenance retained");
 if(scope)hey_region_pop(scope);
 data_equal(&v,text);
 HeyValue isolated=hey_value_copy_isolated(v);data_equal(&isolated,text);hey_value_release(isolated);
 HeyValue shared=hey_value_clone(v);
 HeyValue changed=hey_json_put_key(shared,"added",hey_int(31));
 check(!hey_json_find_value(o,"added"),"COW preserves original object");
 check(hey_json_find_value(changed.as.json_value,"added")->as.int_value==31,"COW result readable");
 hey_value_release(changed);data_equal(&v,text);
 HeyValue removed=hey_json_delete(hey_value_clone(v),hey_string("key_0"));
 check(removed.as.json_value->count==(count?count-1:0),"deletion from compact source");
 check(!hey_json_find_value(removed.as.json_value,"key_0"),"deleted field absent");
 hey_value_release(removed);data_equal(&v,text);
 if(count){hey_json_object_set_take(o,"key_0",hey_int(81));check(hey_json_find_value(o,"key_0")->as.int_value==81,"in-place overwrite");}
 hey_json_object_set_take(o,"added",hey_int(32));
 check(o->count==count+1,"growth keeps count");check(!hey_json_object_entries_inline(o),"growth moves inline entries to heap");
 for(size_t i=1;i<count;i++){char key[40];snprintf(key,sizeof(key),"key_%zu",i);HeyValue *value=hey_json_find_value(o,key);check(value&&value->kind==HEY_INT&&value->as.int_value==(long)i,"hash index survives compact/grow");}
 hey_value_release(v);
}
static void array_case(size_t count,int region){
 char text[8192];size_t at=0;at+=(size_t)snprintf(text+at,sizeof(text)-at,"[");
 for(size_t i=0;i<count;i++)at+=(size_t)snprintf(text+at,sizeof(text)-at,"%s%zu",i?",":"",i);
 snprintf(text+at,sizeof(text)-at,"]");
 void *scope=region?hey_region_push():NULL;
 HeyValue v=build_compact_array(count);HeyJsonArray *a=v.as.array_value;
 check(v.kind==HEY_ARRAY&&a->count==count,"array length");
 check(hey_json_array_capacity(a)==count,"finished array retains no geometric slack");
 if(count&&!region&&count<=(HEY_SMALL_MAX_BYTES-sizeof(*a))/sizeof(HeyValue))check(hey_json_array_values_inline(a),"small parsed array owns one inline block");
 if(region)check(hey_json_array_in_region(a),"array region provenance retained");
 if(scope)hey_region_pop(scope);
 data_equal(&v,text);
 HeyValue appended=hey_json_push(hey_value_clone(v),hey_int(77));
 check(appended.as.array_value!=a&&a->count==count,"shared array COW detaches compact storage");
 check(appended.as.array_value->count==count+1,"shared array COW keeps appended element");
 hey_value_release(appended);data_equal(&v,text);
 HeyJsonArray *copy=hey_json_array_clone(a);hey_json_array_append_take(copy,hey_int(39));
 check(a->count==count&&copy->count==count+1,"clone mutation leaves original array");
 hey_json_array_release(copy);
 if(count){check(hey_json_array_repr(a)==HEY_ARRAY_REPR_I64,"parsed int array uses unboxed i64 storage");}
 if(count){hey_json_array_set_take(a,0,hey_int(71));check(hey_json_array_get_elem(a,0).as.int_value==71,"array indexed store");}
 hey_json_array_append_take(a,hey_int(40));
 check(a->count==count+1&&!hey_json_array_values_inline(a),"array growth clears inline flag");
 for(size_t i=1;i<count;i++){HeyValue el=hey_json_array_get_elem(a,i);check(el.kind==HEY_INT&&el.as.int_value==(long)i,"array values survive growth");}
 hey_json_array_append_take(a,hey_string("widen"));
 check(hey_json_array_repr(a)==HEY_ARRAY_REPR_BOXED&&a->count==count+2,"heterogeneous push widens i64 array to boxed");
 hey_value_release(v);
}
static HeyValue build_nested_sample(void) {
  HeyJsonObject *root = compact_object_seed(3);
  hey_json_object_set_take_range(root, "a\0b", 3, hey_int(1));
  hey_json_object_set_take_range(root, "a\0b", 3, hey_int(2));
  hey_json_object_set_take(root, "unicode", hey_string("\xc3\xa9"));
  HeyJsonObject *inner = compact_object_seed(1);
  HeyValue nums = build_compact_array(3);
  hey_json_array_set_take(nums.as.array_value, 0, hey_int(1));
  hey_json_array_set_take(nums.as.array_value, 1, hey_int(2));
  hey_json_array_set_take(nums.as.array_value, 2, hey_int(3));
  hey_json_object_set_take(inner, "long_key_name", nums);
  HeyValue *arr_box = hey_llvm_json_array_literal_seed_value(3);
  HeyValue arr = hey_runtime_take_boxed_value(arr_box, hey_nil());
  hey_json_array_append_take(arr.as.array_value, hey_json_value_take(inner));
  hey_json_array_append_take(arr.as.array_value, hey_bool(1));
  hey_json_array_append_take(arr.as.array_value, hey_nil());
  hey_json_object_set_take(root, "nested", arr);
  return hey_json_value_take(root);
}
static void nested(void){
 HeyValue value=build_nested_sample();
 check(value.as.json_value->count==3,"duplicate replaces without slot growth");
 HeyValue *number=hey_json_find_value_range(value.as.json_value,"a\0b",3);
 check(number&&number->as.int_value==2,"counted NUL keys remain distinct");
 char *bytes=hey_json_owned_text_mode(value,1);HeyValue again=hey_value_copy_isolated(value);char *other=hey_json_owned_text_mode(again,1);
 check(!strcmp(bytes,other),"canonical nested round trip");free(bytes);free(other);hey_value_release(again);hey_value_release(value);
}
static HeyValue build_and_fail_trailing(void) {
  HeyValue v = hey_nil();
  void *slots[] = {&v};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyJsonObject *inner = compact_object_seed(1);
  hey_json_object_set_take(inner, "long_key_name", build_compact_array(3));
  HeyValue *arr_box = hey_llvm_json_array_literal_seed_value(1);
  v = hey_runtime_take_boxed_value(arr_box, hey_nil());
  hey_json_array_append_take(v.as.array_value, hey_json_value_take(inner));
  hey_runtime_error("unexpected trailing data");
  hey_owned_values_close(&frame);
  return hey_nil();
}
static void completed_recovery(void){
 for(int i=0;i<12;i++){
  HeyRuntimeRecovery recovery;HeyFrameCleanup *before=hey_thread_errors.frames;volatile int returned=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue v=build_and_fail_trailing();hey_value_release(v);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"completed compact value unwinds once");check(hey_thread_errors.frames==before,"cleanup stack restored");hey_runtime_error_silence_pop();hey_runtime_clear_error();
 }
}
static HeyValue build_balance_sample(void) {
  HeyJsonObject *first = compact_object_seed(2);
  HeyValue arr = build_compact_array(3);
  hey_json_array_set_take(arr.as.array_value, 0, hey_int(1));
  hey_json_array_set_take(arr.as.array_value, 1, hey_int(2));
  hey_json_array_set_take(arr.as.array_value, 2, hey_int(3));
  hey_json_object_set_take(first, "first_long_key", arr);
  HeyJsonObject *child = compact_object_seed(1);
  hey_json_object_set_take(child, "child", hey_bool(1));
  hey_json_object_set_take(first, "second_long_key", hey_json_value_take(child));
  HeyJsonObject *second = compact_object_seed(1);
  hey_json_object_set_take(second, "first_long_key", hey_nil());
  HeyValue *outer_box = hey_llvm_json_array_literal_seed_value(2);
  HeyValue outer = hey_runtime_take_boxed_value(outer_box, hey_nil());
  hey_json_array_append_take(outer.as.array_value, hey_json_value_take(first));
  hey_json_array_append_take(outer.as.array_value, hey_json_value_take(second));
  return outer;
}
static void allocation_balance(void){
 for(int i=0;i<8;i++){HeyValue v=build_balance_sample();hey_value_release(v);}
 size_t before[HEY_SMALL_CLASSES],after[HEY_SMALL_CLASSES];hey_small_debug_live(before);
 for(int i=0;i<500;i++){HeyValue v=build_balance_sample();HeyValue copy=hey_value_copy_isolated(v);hey_value_release(v);hey_value_release(copy);}
 hey_small_debug_live(after);
 for(unsigned int i=0;i<HEY_SMALL_CLASSES;i++)check(before[i]==after[i],"container/field allocation credits balance by allocator class");
}

int main(int argc,char **argv){
 hey_runtime_init();const char *scenario=argc>1?argv[1]:"containers";
 if(!strcmp(scenario,"containers")){size_t sizes[]={0,1,2,3,5,9,17,23,24,25,30,31,32,63,65,129};for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++){object_case(sizes[i],0);array_case(sizes[i],0);}}
 else if(!strcmp(scenario,"regions")){object_case(3,1);object_case(25,1);array_case(3,1);array_case(65,1);}
 else if(!strcmp(scenario,"nested"))nested();
 else if(!strcmp(scenario,"recovery"))completed_recovery();
 else if(!strcmp(scenario,"balance"))allocation_balance();
 else return 64;
 hey_runtime_shutdown();printf("JSON_COMPACT_DECODE %s scenario=%s checks=%d\n",failed?"FAIL":"PASS",scenario,checks);return failed?91:0;
}
