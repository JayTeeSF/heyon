#include "../../../runtime/jyt_runtime_bundle.c"
extern JytValue *hey_fn_mixed(JytValue*,JytStr);
extern JytValue *hey_fn_record(JytValue*,JytStr);
extern JytValue *hey_fn_nested(JytValue*,JytStr);
extern JytValue *hey_fn_empty_list(void);
extern JytValue *hey_fn_empty_record(void);
extern JytValue *hey_fn_duplicates(JytValue*);
extern JytValue *hey_fn_loop(int64_t,JytValue*,JytStr);
extern JytValue *hey_fn_body_local(int64_t,JytValue*,JytStr);
extern JytValue *hey_fn_ordered(JytValue*);
extern JytValue *hey_fn_owned(JytStr);
extern JytValue *hey_fn_nil_only(void);
extern JytValue *hey_fn_nil_alias(void);
extern JytValue *hey_fn_nil_fields(void);
extern JytValue *hey_fn_dynamic(JytValue*,int64_t);
extern JytValue *hey_fn_computed(JytStr,JytValue*),*hey_fn_computed_dynamic(JytValue*,JytValue*),*hey_fn_computed_heterogeneous(JytValue*,JytValue*),*hey_fn_computed_duplicate(JytStr,JytValue*,JytValue*),*hey_fn_quoted_labels(JytValue*),*hey_fn_computed_order(JytStr,JytValue*,JytValue*);
static void expect(int ok){if(!ok)abort();}
static JytValue *field(JytValue *v,const char *key){expect(v&&v->kind==JYT_JSON);JytValue *r=jyt_json_find_value(v->as.json_value,key);expect(r!=NULL);return r;}
static void equal(JytValue *a,JytValue *b){expect(a&&b&&jyt_value_equal_borrowed(*a,*b));}
static int64_t exercise(void){
  uint64_t limbs[]={1,1};
  JytValue *inputs[]={jyt_llvm_int_value(19),jyt_llvm_bool_value(1),jyt_llvm_box_value(jyt_big_make(limbs,2,0)),jyt_llvm_box_value(hey_json_from_cstr("{\"field\":[1,true,\"long heap String\"]}")),jyt_llvm_box_value(jyt_nil())};
  size_t lengths[]={0,1,12,13,97};
  for(int repeat=0;repeat<10;repeat++)for(int borrow=0;borrow<2;borrow++)for(int k=0;k<5;k++)for(int i=0;i<5;i++){
    char text[97],wanted[97];memset(text,'x',97);if(lengths[k]>2)text[2]=0;memcpy(wanted,text,97);
    JytStr s=borrow?jyt_str_borrow_bytes(text,lengths[k]):jyt_str_from_bytes(text,lengths[k]);
    JytValue *input=inputs[i];JytValue *alias=jyt_llvm_value_clone_ptr(input);
    JytValue *a=hey_fn_mixed(input,s);expect(a&&a->kind==JYT_ARRAY&&a->as.array_value->count==4);expect(a->as.array_value->values[0].kind==JYT_INT&&a->as.array_value->values[0].as.int_value==1);expect(a->as.array_value->values[1].kind==JYT_BOOL);equal(&a->as.array_value->values[3],input);
    JytValue *b=hey_fn_record(input,s);equal(field(b,"second"),input);
    JytValue *c=hey_fn_nested(input,s);JytValue *inner=field(c,"second");equal(field(inner,"inner"),input);
    JytValue *d=hey_fn_duplicates(input);expect(d->as.json_value->count==1);equal(field(d,"same"),input);
    for(int flag=0;flag<2;flag++){
      JytValue *r=hey_fn_loop(flag,input,s);if(flag){JytValue *f=field(r,"field");expect(f->kind==JYT_ARRAY&&f->as.array_value->count==2);equal(&f->as.array_value->values[1],input);}else equal(r,input);jyt_llvm_release_value_ptr(r);
      r=hey_fn_body_local(flag,input,s);equal(r,input);jyt_llvm_release_value_ptr(r);
    }
    jyt_str_release(&s);memset(text,'Y',97);
    JytValue *stored=&a->as.array_value->values[2];expect(stored->kind==JYT_STRING&&jyt_string_value_length(stored)==lengths[k]&&!memcmp(jyt_string_value_data(stored),wanted,lengths[k]));
    stored=field(b,"first");expect(stored->kind==JYT_STRING&&jyt_string_value_length(stored)==lengths[k]&&!memcmp(jyt_string_value_data(stored),wanted,lengths[k]));
    equal(input,alias);jyt_llvm_release_value_ptr(alias);jyt_llvm_release_value_ptr(a);jyt_llvm_release_value_ptr(b);jyt_llvm_release_value_ptr(c);jyt_llvm_release_value_ptr(d);
  }
  JytValue *a=hey_fn_empty_list(),*b=hey_fn_empty_record();expect(a->kind==JYT_ARRAY&&a->as.array_value->count==0);expect(b->kind==JYT_JSON&&b->as.json_value->count==0);jyt_llvm_release_value_ptr(a);jyt_llvm_release_value_ptr(b);
  a=hey_fn_ordered(inputs[2]);expect(a->as.json_value->count==2);equal(field(a,"first"),inputs[2]);equal(field(a,"second"),inputs[2]);jyt_llvm_release_value_ptr(a);
  JytStr text=jyt_str_from_bytes("a\0long owned String payload",27);a=hey_fn_owned(text);jyt_str_release(&text);expect(a->kind==JYT_ARRAY&&a->as.array_value->count==5);JytValue *v=&a->as.array_value->values[4];expect(v->kind==JYT_STRING&&jyt_string_value_length(v)==9&&!memcmp(jyt_string_value_data(v),"left\0tail",9));jyt_llvm_release_value_ptr(a);
  for(int n=0;n<100;n++){
    a=hey_fn_nil_only();b=hey_fn_nil_alias();expect(a&&b&&a!=b&&a->kind==JYT_NIL&&b->kind==JYT_NIL);jyt_llvm_release_value_ptr(a);jyt_llvm_release_value_ptr(b);
    a=hey_fn_nil_fields();expect(a&&a->kind==JYT_ARRAY&&a->as.array_value->values[0].kind==JYT_NIL);expect(field(&a->as.array_value->values[1],"field")->kind==JYT_NIL);jyt_llvm_release_value_ptr(a);
    for(int flag=0;flag<2;flag++)for(int i=0;i<5;i++){a=hey_fn_dynamic(inputs[i],flag);expect(a!=NULL);if(flag)equal(a,inputs[i]);else expect(a->kind==JYT_NIL);jyt_llvm_release_value_ptr(a);}
  }
  for(int repeat=0;repeat<20;repeat++)for(int borrowed=0;borrowed<2;borrowed++)for(int k=0;k<5;k++){
    char key[97],wanted[97];memset(key,'k',sizeof key);if(lengths[k]>2)key[2]=0;if(repeat%2&&lengths[k])key[0]=(char)0xff;memcpy(wanted,key,sizeof key);
    JytStr text=borrowed?jyt_str_borrow_bytes(key,lengths[k]):jyt_str_from_bytes(key,lengths[k]);
    a=hey_fn_computed(text,inputs[2]);jyt_str_release(&text);memset(key,'X',sizeof key);
    expect(a&&a->kind==JYT_JSON&&a->as.json_value->count==1);
    JytValue found=jyt_json_get(jyt_value_clone(*a),jyt_string_from_range(wanted,lengths[k]));equal(&found,inputs[2]);jyt_value_release(found);
    JytValue decoded=jyt_map_key_value(jyt_json_key_at(a->as.json_value,0),jyt_json_key_length_at(a->as.json_value,0));expect(decoded.kind==JYT_STRING&&jyt_string_value_length(&decoded)==lengths[k]&&!memcmp(jyt_string_value_data(&decoded),wanted,lengths[k]));jyt_value_release(decoded);jyt_llvm_release_value_ptr(a);
  }
  for(int n=0;n<100;n++){
    a=hey_fn_computed_dynamic(inputs[2],inputs[3]);JytValue found=jyt_json_get(jyt_value_clone(*a),jyt_value_clone(*inputs[2]));equal(&found,inputs[3]);jyt_value_release(found);jyt_llvm_release_value_ptr(a);
    a=hey_fn_computed_heterogeneous(inputs[2],inputs[3]);expect(a->as.json_value->count==3);
    found=jyt_json_get(jyt_value_clone(*a),jyt_int(1));equal(&found,inputs[3]);jyt_value_release(found);
    found=jyt_json_get(jyt_value_clone(*a),jyt_string("1"));expect(found.kind==JYT_INT&&found.as.int_value==7);jyt_value_release(found);
    found=jyt_json_get(jyt_value_clone(*a),jyt_value_clone(*inputs[2]));equal(&found,inputs[3]);jyt_value_release(found);jyt_llvm_release_value_ptr(a);
    JytStr first=jyt_str_from_bytes("first",5);a=hey_fn_computed_duplicate(first,inputs[0],inputs[2]);jyt_str_release(&first);expect(a->as.json_value->count==2);equal(field(a,"first"),inputs[2]);equal(field(a,"second"),inputs[0]);expect(!strcmp(jyt_json_key_at(a->as.json_value,0),"first")&&!strcmp(jyt_json_key_at(a->as.json_value,1),"second"));jyt_llvm_release_value_ptr(a);
    a=hey_fn_quoted_labels(inputs[2]);expect(a->as.json_value->count==2);equal(jyt_json_find_value_range(a->as.json_value,"",0),inputs[2]);equal(jyt_json_find_value_range(a->as.json_value,"long\0label",10),inputs[2]);jyt_llvm_release_value_ptr(a);
  }
  JytStr same=jyt_str_from_bytes("same",4);a=hey_fn_computed_order(same,inputs[0],inputs[2]);jyt_str_release(&same);expect(a->as.json_value->count==1);equal(field(a,"same"),inputs[2]);jyt_llvm_release_value_ptr(a);
  for(int n=0;n<100;n++){
    const char text[]="aliased\0String key and field";
    JytValue *key=jyt_llvm_box_value(jyt_string_from_range(text,sizeof text-1));
    JytValue *alias=jyt_llvm_value_clone_ptr(key);
    a=hey_fn_computed_dynamic(key,alias);jyt_llvm_release_value_ptr(alias);jyt_llvm_release_value_ptr(key);
    JytValue decoded=jyt_map_key_value(jyt_json_key_at(a->as.json_value,0),jyt_json_key_length_at(a->as.json_value,0));equal(&decoded,&a->as.json_value->entries[0].value);jyt_value_release(decoded);jyt_llvm_release_value_ptr(a);
    key=jyt_llvm_box_value(jyt_big_make(limbs,2,0));a=hey_fn_computed_dynamic(key,key);jyt_llvm_release_value_ptr(key);
    decoded=jyt_map_key_value(jyt_json_key_at(a->as.json_value,0),jyt_json_key_length_at(a->as.json_value,0));expect(decoded.kind==JYT_BIGINT);equal(&decoded,&a->as.json_value->entries[0].value);jyt_value_release(decoded);jyt_llvm_release_value_ptr(a);
    const char reserved[]={(char)0xff,'1'};key=jyt_llvm_box_value(jyt_string_from_range(reserved,sizeof reserved));
    a=hey_fn_computed_heterogeneous(key,inputs[3]);expect(a->as.json_value->count==3);
    JytValue found=jyt_json_get(jyt_value_clone(*a),jyt_int(1));equal(&found,inputs[3]);jyt_value_release(found);
    found=jyt_json_get(jyt_value_clone(*a),jyt_string("1"));expect(found.kind==JYT_INT&&found.as.int_value==7);jyt_value_release(found);
    found=jyt_json_get(jyt_value_clone(*a),jyt_value_clone(*key));equal(&found,inputs[3]);jyt_value_release(found);jyt_llvm_release_value_ptr(key);jyt_llvm_release_value_ptr(a);
  }
  for(int i=0;i<5;i++)jyt_llvm_release_value_ptr(inputs[i]);return 0;
}
int main(void){jyt_runtime_init();int status=(int)jyt_runtime_run_entry(exercise);jyt_runtime_shutdown();return status;}
