#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static long checks;
#define CHECK(x) do {if(!(x)){fprintf(stderr,"FAIL line=%d\n",__LINE__);exit(1);}checks++;}while(0)
static void error_case(HeyValue *value,HeyValue *base,const char *expected) {
 int before=hey_runtime_error_probe_begin();
 (void)hey_llvm_value_to_i_boxed_base64(value,base);
 CHECK(hey_runtime_error_probe_end(before)==1);
 CHECK(!strcmp(hey_runtime_last_error_message(),expected));
}
int main(void) {
 hey_runtime_init();
 HeyValue *value=hey_llvm_string_value(HEY_SDS_ARG("101"));
 HeyValue *bad_string=hey_llvm_string_value(HEY_SDS_ARG("2"));
 HeyValue base=hey_int(2),floating=hey_float(2.5),yes=hey_bool(1),no=hey_bool(0),nil=hey_nil(),integer_value=hey_int(123);
 for(int i=0;i<2000;i++) {
  CHECK(hey_llvm_value_to_i_boxed_base64(value,&base)==5);
  CHECK(value->kind==HEY_STRING && !strcmp(value->as.string_value,"101") && value->box_refs==0);
  CHECK(base.kind==HEY_INT && base.as.int_value==2);
 }
 const char *base_error="to_i base must be 0 or an integer between 2 and 36";
 HeyValue zero=hey_int(0),max=hey_int(36),low=hey_int(1),negative=hey_int(-1),high=hey_int(37);
 CHECK(hey_llvm_value_to_i_boxed_base64(value,&zero)==101);
 CHECK(hey_llvm_value_to_i_boxed_base64(value,&max)==1297);
 error_case(value,&floating,base_error); error_case(value,bad_string,base_error);
 error_case(value,&yes,base_error);error_case(value,&no,base_error);error_case(value,&nil,base_error);
 error_case(value,&low,base_error);error_case(value,&negative,base_error);error_case(value,&high,base_error);
 error_case(value,NULL,base_error);
 error_case(&integer_value,&floating,base_error);
 error_case(&integer_value,&base,"to_i with a base expects a string");
 error_case(NULL,&base,"to_i with a base expects a string");
 error_case(NULL,NULL,base_error);
 CHECK(value->kind==HEY_STRING && !strcmp(value->as.string_value,"101") && value->box_refs==0);
 CHECK(bad_string->kind==HEY_STRING && !strcmp(bad_string->as.string_value,"2") && bad_string->box_refs==0);
 error_case(bad_string,bad_string,base_error);
 CHECK(bad_string->kind==HEY_STRING && !strcmp(bad_string->as.string_value,"2") && bad_string->box_refs==0);
 CHECK(hey_llvm_value_to_i64(&floating)==2);CHECK(hey_llvm_value_to_i64(&yes)==1);CHECK(hey_llvm_value_to_i64(&no)==0);CHECK(hey_llvm_value_to_i64(&nil)==0);
 HeyValue legacy=hey_string(" -19.5 trailing");CHECK(hey_llvm_value_to_i64(&legacy)==-19);hey_value_release(legacy);
 hey_llvm_release_value_ptr(value);hey_llvm_release_value_ptr(bad_string);hey_runtime_shutdown();
 printf("boxed_base_ownership=PASS checks=%ld clones=borrowed inputs=live error_order=base_first unary=unchanged\n",checks);return 0;
}
