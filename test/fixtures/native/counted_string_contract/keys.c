#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void need(int ok,const char *message){if(!ok){fprintf(stderr,"sized-key: %s\n",message);exit(17);}}
static JytValue text(const char *p,size_t n){JytValue *b=jyt_llvm_string_range_value(p,n);JytValue v=jyt_value_clone(*b);jyt_llvm_release_value_ptr(b);return v;}
static void expect(JytValue map,const char *key,size_t n,long want){JytValue v=jyt_json_get(jyt_value_clone(map),text(key,n));need(v.kind==JYT_INT&&v.as.int_value==want,"complete key lookup");jyt_value_release(v);}
static void missing(JytValue map,const char *key,size_t n){JytValue v=jyt_json_get(jyt_value_clone(map),text(key,n));need(v.kind==JYT_NIL,"missing distinct prefix key");jyt_value_release(v);}
static void check_bytes(JytValue v,const char *p,size_t n){need(v.kind==JYT_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.string_value,p,n)),"key iteration bytes");jyt_value_release(v);}
static JytValue *make_result_error(JytValue *code,JytValue *message){
 JytValue *m=jyt_llvm_json_object_literal_seed_value(4);
 JytValue k_kind=jyt_string("kind"),v_kind=jyt_string("result");
 JytValue *m1=jyt_llvm_json_put_value(m,&k_kind,&v_kind);jyt_llvm_release_value_ptr(m);jyt_value_release(k_kind);jyt_value_release(v_kind);
 JytValue k_ok=jyt_string("ok"),v_ok=jyt_bool(0);
 JytValue *m2=jyt_llvm_json_put_value(m1,&k_ok,&v_ok);jyt_llvm_release_value_ptr(m1);jyt_value_release(k_ok);
 JytValue k_code=jyt_string("code");
 JytValue *m3=jyt_llvm_json_put_value(m2,&k_code,code);jyt_llvm_release_value_ptr(m2);jyt_value_release(k_code);
 JytValue k_err=jyt_string("error");
 JytValue *m4=jyt_llvm_json_put_value(m3,&k_err,message);jyt_llvm_release_value_ptr(m3);jyt_value_release(k_err);
 return m4;
}
int main(int argc,char **argv){need(argc==2,"one mode");jyt_runtime_init();
 if(!strcmp(argv[1],"core"))for(int k=0;k<500;k++){
  JytValue m=jyt_json_empty_object();m=jyt_json_put(m,jyt_string("a"),jyt_int(1));m=jyt_json_put(m,text("a\0b",3),jyt_int(2));m=jyt_json_put(m,text("a\0",2),jyt_int(3));m=jyt_json_put(m,text("\0a",2),jyt_int(4));m=jyt_json_put(m,jyt_string(""),jyt_int(5));
  expect(m,"a",1,1);expect(m,"a\0b",3,2);expect(m,"a\0",2,3);expect(m,"\0a",2,4);expect(m,"",0,5);missing(m,"a\0c",3);
  m=jyt_json_put(m,text("a\0b",3),jyt_int(6));expect(m,"a",1,1);expect(m,"a\0b",3,6);
  JytValue keys=jyt_json_keys(jyt_value_clone(m));check_bytes(jyt_json_get(jyt_value_clone(keys),jyt_int(1)),"a\0b",3);jyt_value_release(keys);
  JytValue h=hey_json_has(jyt_value_clone(m),text("a\0c",3));need(h.kind==JYT_BOOL&&!h.as.bool_value,"has exact key");jyt_value_release(h);
  JytValue alias=jyt_value_clone(m);m=jyt_json_delete(m,text("a\0b",3));expect(alias,"a\0b",3,6);missing(m,"a\0b",3);expect(m,"a",1,1);expect(m,"a\0",2,3);jyt_value_release(alias);jyt_value_release(m);
 }
 else if(!strcmp(argv[1],"index")){
  JytValue m=jyt_json_empty_object();for(int i=0;i<100;i++){char key[4]={'a',0,(char)i,0};m=jyt_json_put(m,text(key,3),jyt_int(i));}
  for(int round=0;round<20;round++)for(int i=0;i<100;i++){char key[4]={'a',0,(char)i,0};expect(m,key,3,i);}
  missing(m,"a",1);JytValue alias=jyt_value_clone(m);m=jyt_json_put(m,text("a\0\x05",3),jyt_int(1005));expect(alias,"a\0\x05",3,5);expect(m,"a\0\x05",3,1005);jyt_value_release(alias);jyt_value_release(m);
 }
 else if(!strcmp(argv[1],"json")){
  JytValue m=hey_json_parse(jyt_string("{\"a\":1,\"a\\u0000b\":2,\"\\u0000\":3,\"a\\u0000\":4,\"\":5}"));
  expect(m,"a",1,1);expect(m,"a\0b",3,2);expect(m,"\0",1,3);expect(m,"a\0",2,4);expect(m,"",0,5);
  JytValue rendered=jyt_json_stringify(jyt_value_clone(m));check_bytes(jyt_value_clone(rendered),"{\"a\":1,\"a\\u0000b\":2,\"\\u0000\":3,\"a\\u0000\":4,\"\":5}",strlen("{\"a\":1,\"a\\u0000b\":2,\"\\u0000\":3,\"a\\u0000\":4,\"\":5}"));
  JytValue round=hey_json_parse(rendered);expect(round,"a\0b",3,2);jyt_value_release(round);
  JytValue canonical=jyt_json_stringify_canonical(jyt_value_clone(m));round=hey_json_parse(canonical);expect(round,"\0",1,3);expect(round,"a\0",2,4);jyt_value_release(round);jyt_value_release(m);
 }
 else if(!strcmp(argv[1],"borrowed")){
  JytValue *m=jyt_llvm_json_object_literal_seed_value(2);jyt_llvm_json_put_key_i64_owned(m,"a",1);JytValue *key=jyt_llvm_string_range_value("a\0b",3);JytValue *value=jyt_llvm_int_value(2);JytValue *next=jyt_llvm_json_put_value(m,key,value);expect(*next,"a",1,1);expect(*next,"a\0b",3,2);jyt_llvm_release_value_ptr(next);jyt_llvm_release_value_ptr(m);jyt_llvm_release_value_ptr(key);jyt_llvm_release_value_ptr(value);
 }
 else if(!strcmp(argv[1],"shapes")){
  const char *keys[]={"a","a\0b","a\0c","a\\x00b","","\\e","a,b"};size_t lens[]={1,3,3,6,0,2,3};long ids[8];
  for(int i=0;i<7;i++){JytValue m=jyt_json_put(jyt_json_empty_object(),text(keys[i],lens[i]),jyt_int(i));JytValue id=jyt_shape_id_value(jyt_value_clone(m));need(id.kind==JYT_INT,"shape ID");ids[i]=id.as.int_value;jyt_value_release(id);jyt_value_release(m);for(int j=0;j<i;j++)need(ids[i]!=ids[j],"complete distinct shape keys");}
  JytValue m=jyt_json_empty_object(),id=jyt_shape_id_value(jyt_value_clone(m));need(id.as.int_value!=ids[4],"empty key differs from empty map");jyt_value_release(id);m=jyt_json_put(m,jyt_string("a"),jyt_int(1));m=jyt_json_put(m,jyt_string("b"),jyt_int(2));id=jyt_shape_id_value(jyt_value_clone(m));need(id.as.int_value!=ids[6],"one comma key differs from two keys");jyt_value_release(id);jyt_value_release(m);
 }
 else if(!strcmp(argv[1],"collections")){
  JytValue items=jyt_json_empty_array();items=jyt_json_push(items,jyt_string("a"));items=jyt_json_push(items,text("a\0b",3));items=jyt_json_push(items,text("a\0b",3));items=jyt_json_push(items,text("a\0c",3));
  JytValue *freq=hey_llvm_collections_frequencies_value(&items);expect(*freq,"a",1,1);expect(*freq,"a\0b",3,2);expect(*freq,"a\0c",3,1);jyt_llvm_release_value_ptr(freq);jyt_value_release(items);
  JytValue records=jyt_json_empty_array();records=jyt_json_push(records,jyt_json_put(jyt_json_empty_object(),text("k\0x",3),text("g\0one",5)));records=jyt_json_push(records,jyt_json_put(jyt_json_empty_object(),text("k\0x",3),text("g\0two",5)));JytValue key=text("k\0x",3);
  JytValue *plucked=hey_llvm_collections_pluck_value(&records,&key);check_bytes(jyt_json_get(jyt_value_clone(*plucked),jyt_int(0)),"g\0one",5);check_bytes(jyt_json_get(jyt_value_clone(*plucked),jyt_int(1)),"g\0two",5);jyt_llvm_release_value_ptr(plucked);
  JytValue *counts=hey_llvm_collections_count_by_key_value(&records,&key);expect(*counts,"g\0one",5,1);expect(*counts,"g\0two",5,1);jyt_llvm_release_value_ptr(counts);
  JytValue *indexed=hey_llvm_collections_index_by_value(&records,&key);JytValue member=jyt_json_get(jyt_value_clone(*indexed),text("g\0two",5));check_bytes(jyt_json_get(member,jyt_value_clone(key)),"g\0two",5);jyt_llvm_release_value_ptr(indexed);
  JytValue first=jyt_json_get(jyt_value_clone(records),jyt_int(0));JytValue path=jyt_json_push(jyt_json_empty_array(),jyt_value_clone(key));JytValue *dug=hey_llvm_collections_dig_value(&first,&path,NULL);check_bytes(jyt_value_clone(*dug),"g\0one",5);jyt_llvm_release_value_ptr(dug);jyt_value_release(path);jyt_value_release(first);jyt_value_release(key);jyt_value_release(records);
 }
 else if(!strcmp(argv[1],"result")){
  JytValue code=text("c\0ode",5),message=text("m\0essage",8);
  for(int i=0;i<2000;i++){
   JytValue *out=make_result_error(&code,&message);
   check_bytes(jyt_json_get_key(jyt_value_clone(*out),"code"),"c\0ode",5);
   check_bytes(jyt_json_get_key(jyt_value_clone(*out),"error"),"m\0essage",8);
   jyt_llvm_release_value_ptr(out);
  }
  check_bytes(code,"c\0ode",5);check_bytes(message,"m\0essage",8);
  code=jyt_int(5);message=jyt_bool(1);JytValue *out=make_result_error(&code,&message);
  JytValue got=jyt_json_get_key(jyt_value_clone(*out),"code");need(got.kind==JYT_INT&&got.as.int_value==5,"Result code keeps its source tag");jyt_value_release(got);
  got=jyt_json_get_key(jyt_value_clone(*out),"error");need(got.kind==JYT_BOOL&&got.as.bool_value,"Result message keeps its source tag");jyt_value_release(got);jyt_llvm_release_value_ptr(out);
  code=jyt_nil();message=jyt_nil();out=make_result_error(&code,&message);got=jyt_json_get_key(jyt_value_clone(*out),"code");need(got.kind==JYT_NIL,"Result nil code remains nil");jyt_value_release(got);jyt_llvm_release_value_ptr(out);
 }
 else need(0,"known mode");jyt_runtime_shutdown();puts("sized-key=PASS");return 0;
}
