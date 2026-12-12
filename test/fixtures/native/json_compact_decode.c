/* Include the ordinary runtime owner to inspect storage, not duplicate JSON. */
#include "../../../runtime/jyt_runtime_bundle.c"
static int failed, checks;
static void check(int yes,const char *why){checks++;if(!yes){failed=1;fprintf(stderr,"compact decode: %s\n",why);}}
static void data_equal(const JytValue *v,const char *wanted){char *s=jyt_json_owned_text_mode(*v,0);check(strcmp(s,wanted)==0,"data bytes preserved");free(s);}

static JytJsonObject *compact_object_seed(size_t capacity) {
  if (jyt_region_current() && capacity > 0 && capacity <= 64) {
    JytJsonObject *o = (JytJsonObject *)jyt_region_carve_object(sizeof(JytJsonObject) + capacity * sizeof(JytJsonPair));
    o->refs = 1;
    o->count = 0;
    o->capacity = (uint32_t)capacity;
    o->shape_id = jyt_empty_object_shape_id();
    o->entries = (JytJsonPair *)(void *)(o + 1);
    o->index = NULL;
    o->keys_borrowed = 0;
    o->in_region = 1;
    return o;
  }
  if (capacity > 0 && capacity <= (JYT_SMALL_MAX_BYTES - sizeof(JytJsonObject)) / sizeof(JytJsonPair)) {
    size_t bytes = sizeof(JytJsonObject) + capacity * sizeof(JytJsonPair);
    JytJsonObject *o = (JytJsonObject *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
    o->refs = 1;
    o->count = 0;
    o->capacity = (uint32_t)capacity;
    o->shape_id = jyt_empty_object_shape_id();
    o->entries = (JytJsonPair *)(void *)(o + 1);
    o->index = NULL;
    o->keys_borrowed = 0;
    o->in_region = 0;
    return o;
  }
  JytJsonObject *o = jyt_json_object_new();
  if (capacity > 0) jyt_json_object_reserve_exact(o, capacity);
  return o;
}

static JytValue build_compact_object(size_t count) {
  JytJsonObject *o = compact_object_seed(count);
  for (size_t i = 0; i < count; i++) {
    char key[40];
    int klen = snprintf(key, sizeof(key), "key_%zu", i);
    jyt_json_object_set_take_range(o, key, (size_t)klen, jyt_int((long)i));
  }
  return jyt_json_value_take(o);
}

static JytValue build_compact_array(size_t count) {
  JytValue *box = jyt_llvm_json_array_literal_seed_value((long)count);
  JytValue v = jyt_runtime_take_boxed_value(box, jyt_nil());
  JytJsonArray *a = v.as.array_value;
  for (size_t i = 0; i < count; i++) {
    jyt_json_array_append_take(a, jyt_int((long)i));
  }
  return v;
}

static void object_case(size_t count,int region){
 char text[32768];size_t at=0;at+=(size_t)snprintf(text+at,sizeof(text)-at,"{");
 for(size_t i=0;i<count;i++)at+=(size_t)snprintf(text+at,sizeof(text)-at,"%s\"key_%zu\":%zu",i?",":"",i,i);
 snprintf(text+at,sizeof(text)-at,"}");
 void *scope=region?jyt_region_push():NULL;
 JytValue v=build_compact_object(count);JytJsonObject *o=v.as.json_value;
 check(v.kind==JYT_JSON&&o->count==count,"object entry count");
 check(o->capacity==count,"finished object retains no geometric slack");
 if(count&&!region&&count<=(JYT_SMALL_MAX_BYTES-sizeof(*o))/sizeof(JytJsonPair))check(jyt_json_object_entries_inline(o),"small parsed object owns one inline block");
 if(region)check(o->in_region,"object region provenance retained");
 if(scope)jyt_region_pop(scope);
 data_equal(&v,text);
 JytValue isolated=jyt_value_copy_isolated(v);data_equal(&isolated,text);jyt_value_release(isolated);
 JytValue shared=jyt_value_clone(v);
 JytValue changed=jyt_json_put_key(shared,"added",jyt_int(31));
 check(!jyt_json_find_value(o,"added"),"COW preserves original object");
 check(jyt_json_find_value(changed.as.json_value,"added")->as.int_value==31,"COW result readable");
 jyt_value_release(changed);data_equal(&v,text);
 JytValue removed=jyt_json_delete(jyt_value_clone(v),jyt_string("key_0"));
 check(removed.as.json_value->count==(count?count-1:0),"deletion from compact source");
 check(!jyt_json_find_value(removed.as.json_value,"key_0"),"deleted field absent");
 jyt_value_release(removed);data_equal(&v,text);
 if(count){jyt_json_object_set_take(o,"key_0",jyt_int(81));check(jyt_json_find_value(o,"key_0")->as.int_value==81,"in-place overwrite");}
 jyt_json_object_set_take(o,"added",jyt_int(32));
 check(o->count==count+1,"growth keeps count");check(!jyt_json_object_entries_inline(o),"growth moves inline entries to heap");
 for(size_t i=1;i<count;i++){char key[40];snprintf(key,sizeof(key),"key_%zu",i);JytValue *value=jyt_json_find_value(o,key);check(value&&value->kind==JYT_INT&&value->as.int_value==(long)i,"hash index survives compact/grow");}
 jyt_value_release(v);
}
static void array_case(size_t count,int region){
 char text[8192];size_t at=0;at+=(size_t)snprintf(text+at,sizeof(text)-at,"[");
 for(size_t i=0;i<count;i++)at+=(size_t)snprintf(text+at,sizeof(text)-at,"%s%zu",i?",":"",i);
 snprintf(text+at,sizeof(text)-at,"]");
 void *scope=region?jyt_region_push():NULL;
 JytValue v=build_compact_array(count);JytJsonArray *a=v.as.array_value;
 check(v.kind==JYT_ARRAY&&a->count==count,"array length");
 check(jyt_json_array_capacity(a)==count,"finished array retains no geometric slack");
 if(count&&!region&&count<=(JYT_SMALL_MAX_BYTES-sizeof(*a))/sizeof(JytValue))check(jyt_json_array_values_inline(a),"small parsed array owns one inline block");
 if(region)check(jyt_json_array_in_region(a),"array region provenance retained");
 if(scope)jyt_region_pop(scope);
 data_equal(&v,text);
 JytValue appended=jyt_json_push(jyt_value_clone(v),jyt_int(77));
 check(appended.as.array_value!=a&&a->count==count,"shared array COW detaches compact storage");
 check(appended.as.array_value->count==count+1,"shared array COW keeps appended element");
 jyt_value_release(appended);data_equal(&v,text);
 JytJsonArray *copy=jyt_json_array_clone(a);jyt_json_array_append_take(copy,jyt_int(39));
 check(a->count==count&&copy->count==count+1,"clone mutation leaves original array");
 jyt_json_array_release(copy);
 if(count){check(jyt_json_array_repr(a)==JYT_ARRAY_REPR_I64,"parsed int array uses unboxed i64 storage");}
 if(count){jyt_json_array_set_take(a,0,jyt_int(71));check(jyt_json_array_get_elem(a,0).as.int_value==71,"array indexed store");}
 jyt_json_array_append_take(a,jyt_int(40));
 check(a->count==count+1&&!jyt_json_array_values_inline(a),"array growth clears inline flag");
 for(size_t i=1;i<count;i++){JytValue el=jyt_json_array_get_elem(a,i);check(el.kind==JYT_INT&&el.as.int_value==(long)i,"array values survive growth");}
 jyt_json_array_append_take(a,jyt_string("widen"));
 check(jyt_json_array_repr(a)==JYT_ARRAY_REPR_BOXED&&a->count==count+2,"heterogeneous push widens i64 array to boxed");
 jyt_value_release(v);
}
static JytValue build_nested_sample(void) {
  JytJsonObject *root = compact_object_seed(3);
  jyt_json_object_set_take_range(root, "a\0b", 3, jyt_int(1));
  jyt_json_object_set_take_range(root, "a\0b", 3, jyt_int(2));
  jyt_json_object_set_take(root, "unicode", jyt_string("\xc3\xa9"));
  JytJsonObject *inner = compact_object_seed(1);
  JytValue nums = build_compact_array(3);
  jyt_json_array_set_take(nums.as.array_value, 0, jyt_int(1));
  jyt_json_array_set_take(nums.as.array_value, 1, jyt_int(2));
  jyt_json_array_set_take(nums.as.array_value, 2, jyt_int(3));
  jyt_json_object_set_take(inner, "long_key_name", nums);
  JytValue *arr_box = jyt_llvm_json_array_literal_seed_value(3);
  JytValue arr = jyt_runtime_take_boxed_value(arr_box, jyt_nil());
  jyt_json_array_append_take(arr.as.array_value, jyt_json_value_take(inner));
  jyt_json_array_append_take(arr.as.array_value, jyt_bool(1));
  jyt_json_array_append_take(arr.as.array_value, jyt_nil());
  jyt_json_object_set_take(root, "nested", arr);
  return jyt_json_value_take(root);
}
static void nested(void){
 JytValue value=build_nested_sample();
 check(value.as.json_value->count==3,"duplicate replaces without slot growth");
 JytValue *number=jyt_json_find_value_range(value.as.json_value,"a\0b",3);
 check(number&&number->as.int_value==2,"counted NUL keys remain distinct");
 char *bytes=jyt_json_owned_text_mode(value,1);JytValue again=jyt_value_copy_isolated(value);char *other=jyt_json_owned_text_mode(again,1);
 check(!strcmp(bytes,other),"canonical nested round trip");free(bytes);free(other);jyt_value_release(again);jyt_value_release(value);
}
static JytValue build_and_fail_trailing(void) {
  JytValue v = jyt_nil();
  void *slots[] = {&v};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "V", 1);
  JytJsonObject *inner = compact_object_seed(1);
  jyt_json_object_set_take(inner, "long_key_name", build_compact_array(3));
  JytValue *arr_box = jyt_llvm_json_array_literal_seed_value(1);
  v = jyt_runtime_take_boxed_value(arr_box, jyt_nil());
  jyt_json_array_append_take(v.as.array_value, jyt_json_value_take(inner));
  jyt_runtime_error("unexpected trailing data");
  jyt_owned_values_close(&frame);
  return jyt_nil();
}
static void completed_recovery(void){
 for(int i=0;i<12;i++){
  JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue v=build_and_fail_trailing();jyt_value_release(v);returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"completed compact value unwinds once");check(jyt_thread_errors.frames==before,"cleanup stack restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
 }
}
static JytValue build_balance_sample(void) {
  JytJsonObject *first = compact_object_seed(2);
  JytValue arr = build_compact_array(3);
  jyt_json_array_set_take(arr.as.array_value, 0, jyt_int(1));
  jyt_json_array_set_take(arr.as.array_value, 1, jyt_int(2));
  jyt_json_array_set_take(arr.as.array_value, 2, jyt_int(3));
  jyt_json_object_set_take(first, "first_long_key", arr);
  JytJsonObject *child = compact_object_seed(1);
  jyt_json_object_set_take(child, "child", jyt_bool(1));
  jyt_json_object_set_take(first, "second_long_key", jyt_json_value_take(child));
  JytJsonObject *second = compact_object_seed(1);
  jyt_json_object_set_take(second, "first_long_key", jyt_nil());
  JytValue *outer_box = jyt_llvm_json_array_literal_seed_value(2);
  JytValue outer = jyt_runtime_take_boxed_value(outer_box, jyt_nil());
  jyt_json_array_append_take(outer.as.array_value, jyt_json_value_take(first));
  jyt_json_array_append_take(outer.as.array_value, jyt_json_value_take(second));
  return outer;
}
static void allocation_balance(void){
 for(int i=0;i<8;i++){JytValue v=build_balance_sample();jyt_value_release(v);}
 size_t before[JYT_SMALL_CLASSES],after[JYT_SMALL_CLASSES];jyt_small_debug_live(before);
 for(int i=0;i<500;i++){JytValue v=build_balance_sample();JytValue copy=jyt_value_copy_isolated(v);jyt_value_release(v);jyt_value_release(copy);}
 jyt_small_debug_live(after);
 for(unsigned int i=0;i<JYT_SMALL_CLASSES;i++)check(before[i]==after[i],"container/field allocation credits balance by allocator class");
}

int main(int argc,char **argv){
 jyt_runtime_init();const char *scenario=argc>1?argv[1]:"containers";
 if(!strcmp(scenario,"containers")){size_t sizes[]={0,1,2,3,5,9,17,23,24,25,30,31,32,63,65,129};for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++){object_case(sizes[i],0);array_case(sizes[i],0);}}
 else if(!strcmp(scenario,"regions")){object_case(3,1);object_case(25,1);array_case(3,1);array_case(65,1);}
 else if(!strcmp(scenario,"nested"))nested();
 else if(!strcmp(scenario,"recovery"))completed_recovery();
 else if(!strcmp(scenario,"balance"))allocation_balance();
 else return 64;
 jyt_runtime_shutdown();printf("JSON_COMPACT_DECODE %s scenario=%s checks=%d\n",failed?"FAIL":"PASS",scenario,checks);return failed?91:0;
}
