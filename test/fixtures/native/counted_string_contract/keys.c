#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void need(int ok,const char *message){if(!ok){fprintf(stderr,"sized-key: %s\n",message);exit(17);}}
static HeyValue text(const char *p,size_t n){HeyValue *b=hey_llvm_string_range_value(p,n);HeyValue v=hey_value_clone(*b);hey_llvm_release_value_ptr(b);return v;}
static void expect(HeyValue map,const char *key,size_t n,long want){HeyValue v=hey_json_get(hey_value_clone(map),text(key,n));need(v.kind==HEY_INT&&v.as.int_value==want,"complete key lookup");hey_value_release(v);}
static void missing(HeyValue map,const char *key,size_t n){HeyValue v=hey_json_get(hey_value_clone(map),text(key,n));need(v.kind==HEY_NIL,"missing distinct prefix key");hey_value_release(v);}
static void check_bytes(HeyValue v,const char *p,size_t n){need(v.kind==HEY_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.string_value,p,n)),"key iteration bytes");hey_value_release(v);}
static HeyValue *make_result_error(HeyValue *code,HeyValue *message){
 HeyValue *m=hey_llvm_json_object_literal_seed_value(4);
 HeyValue k_kind=hey_string("kind"),v_kind=hey_string("result");
 HeyValue *m1=hey_llvm_json_put_value(m,&k_kind,&v_kind);hey_llvm_release_value_ptr(m);hey_value_release(k_kind);hey_value_release(v_kind);
 HeyValue k_ok=hey_string("ok"),v_ok=hey_bool(0);
 HeyValue *m2=hey_llvm_json_put_value(m1,&k_ok,&v_ok);hey_llvm_release_value_ptr(m1);hey_value_release(k_ok);
 HeyValue k_code=hey_string("code");
 HeyValue *m3=hey_llvm_json_put_value(m2,&k_code,code);hey_llvm_release_value_ptr(m2);hey_value_release(k_code);
 HeyValue k_err=hey_string("error");
 HeyValue *m4=hey_llvm_json_put_value(m3,&k_err,message);hey_llvm_release_value_ptr(m3);hey_value_release(k_err);
 return m4;
}
int main(int argc,char **argv){need(argc==2,"one mode");hey_runtime_init();
 if(!strcmp(argv[1],"core"))for(int k=0;k<500;k++){
  HeyValue m=hey_json_empty_object();m=hey_json_put(m,hey_string("a"),hey_int(1));m=hey_json_put(m,text("a\0b",3),hey_int(2));m=hey_json_put(m,text("a\0",2),hey_int(3));m=hey_json_put(m,text("\0a",2),hey_int(4));m=hey_json_put(m,hey_string(""),hey_int(5));
  expect(m,"a",1,1);expect(m,"a\0b",3,2);expect(m,"a\0",2,3);expect(m,"\0a",2,4);expect(m,"",0,5);missing(m,"a\0c",3);
  m=hey_json_put(m,text("a\0b",3),hey_int(6));expect(m,"a",1,1);expect(m,"a\0b",3,6);
  HeyValue keys=hey_json_keys(hey_value_clone(m));check_bytes(hey_json_get(hey_value_clone(keys),hey_int(1)),"a\0b",3);hey_value_release(keys);
  HeyValue h=hey_json_has(hey_value_clone(m),text("a\0c",3));need(h.kind==HEY_BOOL&&!h.as.bool_value,"has exact key");hey_value_release(h);
  HeyValue alias=hey_value_clone(m);m=hey_json_delete(m,text("a\0b",3));expect(alias,"a\0b",3,6);missing(m,"a\0b",3);expect(m,"a",1,1);expect(m,"a\0",2,3);hey_value_release(alias);hey_value_release(m);
 }
 else if(!strcmp(argv[1],"index")){
  HeyValue m=hey_json_empty_object();for(int i=0;i<100;i++){char key[4]={'a',0,(char)i,0};m=hey_json_put(m,text(key,3),hey_int(i));}
  for(int round=0;round<20;round++)for(int i=0;i<100;i++){char key[4]={'a',0,(char)i,0};expect(m,key,3,i);}
  missing(m,"a",1);HeyValue alias=hey_value_clone(m);m=hey_json_put(m,text("a\0\x05",3),hey_int(1005));expect(alias,"a\0\x05",3,5);expect(m,"a\0\x05",3,1005);hey_value_release(alias);hey_value_release(m);
 }
 else if(!strcmp(argv[1],"json")){
  HeyValue m=hey_json_parse(hey_string("{\"a\":1,\"a\\u0000b\":2,\"\\u0000\":3,\"a\\u0000\":4,\"\":5}"));
  expect(m,"a",1,1);expect(m,"a\0b",3,2);expect(m,"\0",1,3);expect(m,"a\0",2,4);expect(m,"",0,5);
  HeyValue rendered=hey_json_stringify(hey_value_clone(m));check_bytes(hey_value_clone(rendered),"{\"a\":1,\"a\\u0000b\":2,\"\\u0000\":3,\"a\\u0000\":4,\"\":5}",strlen("{\"a\":1,\"a\\u0000b\":2,\"\\u0000\":3,\"a\\u0000\":4,\"\":5}"));
  HeyValue round=hey_json_parse(rendered);expect(round,"a\0b",3,2);hey_value_release(round);
  HeyValue canonical=hey_json_stringify_canonical(hey_value_clone(m));round=hey_json_parse(canonical);expect(round,"\0",1,3);expect(round,"a\0",2,4);hey_value_release(round);hey_value_release(m);
 }
 else if(!strcmp(argv[1],"borrowed")){
  HeyValue *m=hey_llvm_json_object_literal_seed_value(2);hey_llvm_json_put_key_i64_owned(m,"a",1);HeyValue *key=hey_llvm_string_range_value("a\0b",3);HeyValue *value=hey_llvm_int_value(2);HeyValue *next=hey_llvm_json_put_value(m,key,value);expect(*next,"a",1,1);expect(*next,"a\0b",3,2);hey_llvm_release_value_ptr(next);hey_llvm_release_value_ptr(m);hey_llvm_release_value_ptr(key);hey_llvm_release_value_ptr(value);
 }
 else if(!strcmp(argv[1],"shapes")){
  const char *keys[]={"a","a\0b","a\0c","a\\x00b","","\\e","a,b"};size_t lens[]={1,3,3,6,0,2,3};long ids[8];
  for(int i=0;i<7;i++){HeyValue m=hey_json_put(hey_json_empty_object(),text(keys[i],lens[i]),hey_int(i));HeyValue id=hey_shape_id_value(hey_value_clone(m));need(id.kind==HEY_INT,"shape ID");ids[i]=id.as.int_value;hey_value_release(id);hey_value_release(m);for(int j=0;j<i;j++)need(ids[i]!=ids[j],"complete distinct shape keys");}
  HeyValue m=hey_json_empty_object(),id=hey_shape_id_value(hey_value_clone(m));need(id.as.int_value!=ids[4],"empty key differs from empty map");hey_value_release(id);m=hey_json_put(m,hey_string("a"),hey_int(1));m=hey_json_put(m,hey_string("b"),hey_int(2));id=hey_shape_id_value(hey_value_clone(m));need(id.as.int_value!=ids[6],"one comma key differs from two keys");hey_value_release(id);hey_value_release(m);
 }
 else if(!strcmp(argv[1],"collections")){
  HeyValue items=hey_json_empty_array();items=hey_json_push(items,hey_string("a"));items=hey_json_push(items,text("a\0b",3));items=hey_json_push(items,text("a\0b",3));items=hey_json_push(items,text("a\0c",3));
  HeyValue *freq=hey_llvm_collections_frequencies_value(&items);expect(*freq,"a",1,1);expect(*freq,"a\0b",3,2);expect(*freq,"a\0c",3,1);hey_llvm_release_value_ptr(freq);hey_value_release(items);
  HeyValue records=hey_json_empty_array();records=hey_json_push(records,hey_json_put(hey_json_empty_object(),text("k\0x",3),text("g\0one",5)));records=hey_json_push(records,hey_json_put(hey_json_empty_object(),text("k\0x",3),text("g\0two",5)));HeyValue key=text("k\0x",3);
  HeyValue *plucked=hey_llvm_collections_pluck_value(&records,&key);check_bytes(hey_json_get(hey_value_clone(*plucked),hey_int(0)),"g\0one",5);check_bytes(hey_json_get(hey_value_clone(*plucked),hey_int(1)),"g\0two",5);hey_llvm_release_value_ptr(plucked);
  HeyValue *counts=hey_llvm_collections_count_by_key_value(&records,&key);expect(*counts,"g\0one",5,1);expect(*counts,"g\0two",5,1);hey_llvm_release_value_ptr(counts);
  HeyValue *indexed=hey_llvm_collections_index_by_value(&records,&key);HeyValue member=hey_json_get(hey_value_clone(*indexed),text("g\0two",5));check_bytes(hey_json_get(member,hey_value_clone(key)),"g\0two",5);hey_llvm_release_value_ptr(indexed);
  HeyValue first=hey_json_get(hey_value_clone(records),hey_int(0));HeyValue path=hey_json_push(hey_json_empty_array(),hey_value_clone(key));HeyValue *dug=hey_llvm_collections_dig_value(&first,&path,NULL);check_bytes(hey_value_clone(*dug),"g\0one",5);hey_llvm_release_value_ptr(dug);hey_value_release(path);hey_value_release(first);hey_value_release(key);hey_value_release(records);
 }
 else if(!strcmp(argv[1],"result")){
  HeyValue code=text("c\0ode",5),message=text("m\0essage",8);
  for(int i=0;i<2000;i++){
   HeyValue *out=make_result_error(&code,&message);
   check_bytes(hey_json_get_key(hey_value_clone(*out),"code"),"c\0ode",5);
   check_bytes(hey_json_get_key(hey_value_clone(*out),"error"),"m\0essage",8);
   hey_llvm_release_value_ptr(out);
  }
  check_bytes(code,"c\0ode",5);check_bytes(message,"m\0essage",8);
  code=hey_int(5);message=hey_bool(1);HeyValue *out=make_result_error(&code,&message);
  HeyValue got=hey_json_get_key(hey_value_clone(*out),"code");need(got.kind==HEY_INT&&got.as.int_value==5,"Result code keeps its source tag");hey_value_release(got);
  got=hey_json_get_key(hey_value_clone(*out),"error");need(got.kind==HEY_BOOL&&got.as.bool_value,"Result message keeps its source tag");hey_value_release(got);hey_llvm_release_value_ptr(out);
  code=hey_nil();message=hey_nil();out=make_result_error(&code,&message);got=hey_json_get_key(hey_value_clone(*out),"code");need(got.kind==HEY_NIL,"Result nil code remains nil");hey_value_release(got);hey_llvm_release_value_ptr(out);
 }
 else need(0,"known mode");hey_runtime_shutdown();puts("sized-key=PASS");return 0;
}
