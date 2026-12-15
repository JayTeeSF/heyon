#include "../../../runtime/hey_runtime_bundle.c"
extern HeyValue *hey_fn_mixed(HeyValue*,HeyStr);
extern HeyValue *hey_fn_record(HeyValue*,HeyStr);
extern HeyValue *hey_fn_nested(HeyValue*,HeyStr);
extern HeyValue *hey_fn_empty_list(void);
extern HeyValue *hey_fn_empty_record(void);
extern HeyValue *hey_fn_duplicates(HeyValue*);
extern HeyValue *hey_fn_loop(int64_t,HeyValue*,HeyStr);
extern HeyValue *hey_fn_body_local(int64_t,HeyValue*,HeyStr);
extern HeyValue *hey_fn_ordered(HeyValue*);
extern HeyValue *hey_fn_owned(HeyStr);
extern HeyValue *hey_fn_nil_only(void);
extern HeyValue *hey_fn_nil_alias(void);
extern HeyValue *hey_fn_nil_fields(void);
extern HeyValue *hey_fn_dynamic(HeyValue*,int64_t);
extern HeyValue *hey_fn_computed(HeyStr,HeyValue*),*hey_fn_computed_dynamic(HeyValue*,HeyValue*),*hey_fn_computed_heterogeneous(HeyValue*,HeyValue*),*hey_fn_computed_duplicate(HeyStr,HeyValue*,HeyValue*),*hey_fn_quoted_labels(HeyValue*),*hey_fn_computed_order(HeyStr,HeyValue*,HeyValue*);
static void expect(int ok){if(!ok)abort();}
static HeyValue *field(HeyValue *v,const char *key){expect(v&&v->kind==HEY_JSON);HeyValue *r=hey_json_find_value(v->as.json_value,key);expect(r!=NULL);return r;}
static void equal(HeyValue *a,HeyValue *b){expect(a&&b&&hey_value_equal_borrowed(*a,*b));}
static int64_t exercise(void){
  uint64_t limbs[]={1,1};
  HeyValue *inputs[]={hey_llvm_int_value(19),hey_llvm_bool_value(1),hey_llvm_box_value(hey_big_make(limbs,2,0)),hey_llvm_box_value(hey_json_from_cstr("{\"field\":[1,true,\"long heap String\"]}")),hey_llvm_box_value(hey_nil())};
  size_t lengths[]={0,1,12,13,97};
  for(int repeat=0;repeat<10;repeat++)for(int borrow=0;borrow<2;borrow++)for(int k=0;k<5;k++)for(int i=0;i<5;i++){
    char text[97],wanted[97];memset(text,'x',97);if(lengths[k]>2)text[2]=0;memcpy(wanted,text,97);
    HeyStr s=borrow?hey_str_borrow_bytes(text,lengths[k]):hey_str_from_bytes(text,lengths[k]);
    HeyValue *input=inputs[i];HeyValue *alias=hey_llvm_value_clone_ptr(input);
    HeyValue *a=hey_fn_mixed(input,s);expect(a&&a->kind==HEY_ARRAY&&a->as.array_value->count==4);expect(a->as.array_value->values[0].kind==HEY_INT&&a->as.array_value->values[0].as.int_value==1);expect(a->as.array_value->values[1].kind==HEY_BOOL);equal(&a->as.array_value->values[3],input);
    HeyValue *b=hey_fn_record(input,s);equal(field(b,"second"),input);
    HeyValue *c=hey_fn_nested(input,s);HeyValue *inner=field(c,"second");equal(field(inner,"inner"),input);
    HeyValue *d=hey_fn_duplicates(input);expect(d->as.json_value->count==1);equal(field(d,"same"),input);
    for(int flag=0;flag<2;flag++){
      HeyValue *r=hey_fn_loop(flag,input,s);if(flag){HeyValue *f=field(r,"field");expect(f->kind==HEY_ARRAY&&f->as.array_value->count==2);equal(&f->as.array_value->values[1],input);}else equal(r,input);hey_llvm_release_value_ptr(r);
      r=hey_fn_body_local(flag,input,s);equal(r,input);hey_llvm_release_value_ptr(r);
    }
    hey_str_release(&s);memset(text,'Y',97);
    HeyValue *stored=&a->as.array_value->values[2];expect(stored->kind==HEY_STRING&&hey_string_value_length(stored)==lengths[k]&&!memcmp(hey_string_value_data(stored),wanted,lengths[k]));
    stored=field(b,"first");expect(stored->kind==HEY_STRING&&hey_string_value_length(stored)==lengths[k]&&!memcmp(hey_string_value_data(stored),wanted,lengths[k]));
    equal(input,alias);hey_llvm_release_value_ptr(alias);hey_llvm_release_value_ptr(a);hey_llvm_release_value_ptr(b);hey_llvm_release_value_ptr(c);hey_llvm_release_value_ptr(d);
  }
  HeyValue *a=hey_fn_empty_list(),*b=hey_fn_empty_record();expect(a->kind==HEY_ARRAY&&a->as.array_value->count==0);expect(b->kind==HEY_JSON&&b->as.json_value->count==0);hey_llvm_release_value_ptr(a);hey_llvm_release_value_ptr(b);
  a=hey_fn_ordered(inputs[2]);expect(a->as.json_value->count==2);equal(field(a,"first"),inputs[2]);equal(field(a,"second"),inputs[2]);hey_llvm_release_value_ptr(a);
  HeyStr text=hey_str_from_bytes("a\0long owned String payload",27);a=hey_fn_owned(text);hey_str_release(&text);expect(a->kind==HEY_ARRAY&&a->as.array_value->count==5);HeyValue *v=&a->as.array_value->values[4];expect(v->kind==HEY_STRING&&hey_string_value_length(v)==9&&!memcmp(hey_string_value_data(v),"left\0tail",9));hey_llvm_release_value_ptr(a);
  for(int n=0;n<100;n++){
    a=hey_fn_nil_only();b=hey_fn_nil_alias();expect(a&&b&&a!=b&&a->kind==HEY_NIL&&b->kind==HEY_NIL);hey_llvm_release_value_ptr(a);hey_llvm_release_value_ptr(b);
    a=hey_fn_nil_fields();expect(a&&a->kind==HEY_ARRAY&&a->as.array_value->values[0].kind==HEY_NIL);expect(field(&a->as.array_value->values[1],"field")->kind==HEY_NIL);hey_llvm_release_value_ptr(a);
    for(int flag=0;flag<2;flag++)for(int i=0;i<5;i++){a=hey_fn_dynamic(inputs[i],flag);expect(a!=NULL);if(flag)equal(a,inputs[i]);else expect(a->kind==HEY_NIL);hey_llvm_release_value_ptr(a);}
  }
  for(int repeat=0;repeat<20;repeat++)for(int borrowed=0;borrowed<2;borrowed++)for(int k=0;k<5;k++){
    char key[97],wanted[97];memset(key,'k',sizeof key);if(lengths[k]>2)key[2]=0;if(repeat%2&&lengths[k])key[0]=(char)0xff;memcpy(wanted,key,sizeof key);
    HeyStr text=borrowed?hey_str_borrow_bytes(key,lengths[k]):hey_str_from_bytes(key,lengths[k]);
    a=hey_fn_computed(text,inputs[2]);hey_str_release(&text);memset(key,'X',sizeof key);
    expect(a&&a->kind==HEY_JSON&&a->as.json_value->count==1);
    HeyValue found=hey_json_get(hey_value_clone(*a),hey_string_from_range(wanted,lengths[k]));equal(&found,inputs[2]);hey_value_release(found);
    HeyValue decoded=hey_map_key_value(hey_json_key_at(a->as.json_value,0),hey_json_key_length_at(a->as.json_value,0));expect(decoded.kind==HEY_STRING&&hey_string_value_length(&decoded)==lengths[k]&&!memcmp(hey_string_value_data(&decoded),wanted,lengths[k]));hey_value_release(decoded);hey_llvm_release_value_ptr(a);
  }
  for(int n=0;n<100;n++){
    a=hey_fn_computed_dynamic(inputs[2],inputs[3]);HeyValue found=hey_json_get(hey_value_clone(*a),hey_value_clone(*inputs[2]));equal(&found,inputs[3]);hey_value_release(found);hey_llvm_release_value_ptr(a);
    a=hey_fn_computed_heterogeneous(inputs[2],inputs[3]);expect(a->as.json_value->count==3);
    found=hey_json_get(hey_value_clone(*a),hey_int(1));equal(&found,inputs[3]);hey_value_release(found);
    found=hey_json_get(hey_value_clone(*a),hey_string("1"));expect(found.kind==HEY_INT&&found.as.int_value==7);hey_value_release(found);
    found=hey_json_get(hey_value_clone(*a),hey_value_clone(*inputs[2]));equal(&found,inputs[3]);hey_value_release(found);hey_llvm_release_value_ptr(a);
    HeyStr first=hey_str_from_bytes("first",5);a=hey_fn_computed_duplicate(first,inputs[0],inputs[2]);hey_str_release(&first);expect(a->as.json_value->count==2);equal(field(a,"first"),inputs[2]);equal(field(a,"second"),inputs[0]);expect(!strcmp(hey_json_key_at(a->as.json_value,0),"first")&&!strcmp(hey_json_key_at(a->as.json_value,1),"second"));hey_llvm_release_value_ptr(a);
    a=hey_fn_quoted_labels(inputs[2]);expect(a->as.json_value->count==2);equal(hey_json_find_value_range(a->as.json_value,"",0),inputs[2]);equal(hey_json_find_value_range(a->as.json_value,"long\0label",10),inputs[2]);hey_llvm_release_value_ptr(a);
  }
  HeyStr same=hey_str_from_bytes("same",4);a=hey_fn_computed_order(same,inputs[0],inputs[2]);hey_str_release(&same);expect(a->as.json_value->count==1);equal(field(a,"same"),inputs[2]);hey_llvm_release_value_ptr(a);
  for(int n=0;n<100;n++){
    const char text[]="aliased\0String key and field";
    HeyValue *key=hey_llvm_box_value(hey_string_from_range(text,sizeof text-1));
    HeyValue *alias=hey_llvm_value_clone_ptr(key);
    a=hey_fn_computed_dynamic(key,alias);hey_llvm_release_value_ptr(alias);hey_llvm_release_value_ptr(key);
    HeyValue decoded=hey_map_key_value(hey_json_key_at(a->as.json_value,0),hey_json_key_length_at(a->as.json_value,0));equal(&decoded,&a->as.json_value->entries[0].value);hey_value_release(decoded);hey_llvm_release_value_ptr(a);
    key=hey_llvm_box_value(hey_big_make(limbs,2,0));a=hey_fn_computed_dynamic(key,key);hey_llvm_release_value_ptr(key);
    decoded=hey_map_key_value(hey_json_key_at(a->as.json_value,0),hey_json_key_length_at(a->as.json_value,0));expect(decoded.kind==HEY_BIGINT);equal(&decoded,&a->as.json_value->entries[0].value);hey_value_release(decoded);hey_llvm_release_value_ptr(a);
    const char reserved[]={(char)0xff,'1'};key=hey_llvm_box_value(hey_string_from_range(reserved,sizeof reserved));
    a=hey_fn_computed_heterogeneous(key,inputs[3]);expect(a->as.json_value->count==3);
    HeyValue found=hey_json_get(hey_value_clone(*a),hey_int(1));equal(&found,inputs[3]);hey_value_release(found);
    found=hey_json_get(hey_value_clone(*a),hey_string("1"));expect(found.kind==HEY_INT&&found.as.int_value==7);hey_value_release(found);
    found=hey_json_get(hey_value_clone(*a),hey_value_clone(*key));equal(&found,inputs[3]);hey_value_release(found);hey_llvm_release_value_ptr(key);hey_llvm_release_value_ptr(a);
  }
  for(int i=0;i<5;i++)hey_llvm_release_value_ptr(inputs[i]);return 0;
}
int main(void){hey_runtime_init();int status=(int)hey_runtime_run_entry(exercise);hey_runtime_shutdown();return status;}
