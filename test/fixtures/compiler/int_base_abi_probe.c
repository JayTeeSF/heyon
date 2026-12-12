#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static long checks;
#define CHECK(x) do {if(!(x)){fprintf(stderr,"FAIL line=%d\n",__LINE__);exit(1);}checks++;}while(0)
static void error_case(JytValue *value,JytValue *base,const char *expected) {
 int before=hey_runtime_error_probe_begin();
 (void)jyt_llvm_value_to_i_boxed_base64(value,base);
 CHECK(hey_runtime_error_probe_end(before)==1);
 CHECK(!strcmp(jyt_runtime_last_error_message(),expected));
}
int main(void) {
 jyt_runtime_init();
 JytValue *value=hey_llvm_string_value(HEY_SDS_ARG("101"));
 JytValue *bad_string=hey_llvm_string_value(HEY_SDS_ARG("2"));
 JytValue base=jyt_int(2),floating=jyt_float(2.5),yes=jyt_bool(1),no=jyt_bool(0),nil=jyt_nil(),integer_value=jyt_int(123);
 for(int i=0;i<2000;i++) {
  CHECK(jyt_llvm_value_to_i_boxed_base64(value,&base)==5);
  CHECK(value->kind==JYT_STRING && !strcmp(value->as.string_value,"101") && value->box_refs==0);
  CHECK(base.kind==JYT_INT && base.as.int_value==2);
 }
 const char *base_error="to_i base must be 0 or an integer between 2 and 36";
 JytValue zero=jyt_int(0),max=jyt_int(36),low=jyt_int(1),negative=jyt_int(-1),high=jyt_int(37);
 CHECK(jyt_llvm_value_to_i_boxed_base64(value,&zero)==101);
 CHECK(jyt_llvm_value_to_i_boxed_base64(value,&max)==1297);
 error_case(value,&floating,base_error); error_case(value,bad_string,base_error);
 error_case(value,&yes,base_error);error_case(value,&no,base_error);error_case(value,&nil,base_error);
 error_case(value,&low,base_error);error_case(value,&negative,base_error);error_case(value,&high,base_error);
 error_case(value,NULL,base_error);
 error_case(&integer_value,&floating,base_error);
 error_case(&integer_value,&base,"to_i with a base expects a string");
 error_case(NULL,&base,"to_i with a base expects a string");
 error_case(NULL,NULL,base_error);
 CHECK(value->kind==JYT_STRING && !strcmp(value->as.string_value,"101") && value->box_refs==0);
 CHECK(bad_string->kind==JYT_STRING && !strcmp(bad_string->as.string_value,"2") && bad_string->box_refs==0);
 error_case(bad_string,bad_string,base_error);
 CHECK(bad_string->kind==JYT_STRING && !strcmp(bad_string->as.string_value,"2") && bad_string->box_refs==0);
 CHECK(jyt_llvm_value_to_i64(&floating)==2);CHECK(jyt_llvm_value_to_i64(&yes)==1);CHECK(jyt_llvm_value_to_i64(&no)==0);CHECK(jyt_llvm_value_to_i64(&nil)==0);
 JytValue legacy=jyt_string(" -19.5 trailing");CHECK(jyt_llvm_value_to_i64(&legacy)==-19);jyt_value_release(legacy);
 jyt_llvm_release_value_ptr(value);jyt_llvm_release_value_ptr(bad_string);jyt_runtime_shutdown();
 printf("boxed_base_ownership=PASS checks=%ld clones=borrowed inputs=live error_order=base_first unary=unchanged\n",checks);return 0;
}
