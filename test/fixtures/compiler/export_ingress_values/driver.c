#include "jyt_runtime.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern JytValue *jyt_llvm_float_value(double);
extern JytValue *export_string(JytValue *);
extern JytValue *export_string_branch(JytValue *, JytValue *);
extern JytValue *export_string_length(JytValue *);
extern JytValue *export_string_nil(JytValue *);
extern JytValue *export_float(JytValue *);
extern double raw_float(double);
extern char *hey_test_real_to_raw(JytValue *);
extern void hey_test_real_string_release(char *);
static char *active[16];
static unsigned long made, freed;
char *hey_llvm_value_to_raw_string_cstr(JytValue *value) {
  char *out = hey_test_real_to_raw(value);
  for (int i=0;i<16;i++) if (!active[i]) { active[i]=out; made++; return out; }
  fprintf(stderr,"ingress-registry-overflow\n"); exit(18);
}
void jyt_llvm_release_string_ptr(char *value) {
  for (int i=0;i<16;i++) if (value && active[i]==value) {
    if (getenv("HEY_TEST_DROP_INGRESS_FREE")) return;
    active[i]=NULL; freed++; break;
  }
  hey_test_real_string_release(value);
}
static void check(int good,const char *why) {
  if (!good) { fprintf(stderr,"FAIL %s made=%lu freed=%lu\n",why,made,freed); exit(17); }
}
static void discharged(void) { check(made==freed,"owned-ingress-not-discharged"); }
static void text_case(int branch,int take) {
  JytValue *input=hey_llvm_string_value(HEY_SDS_ARG("original"));
  JytValue *flag=jyt_llvm_bool_value(take);
  JytValue *out=branch ? export_string_branch(input,flag) : export_string(input);
  check(input->kind==JYT_STRING && !strcmp(input->as.string_value,"original"),"caller-box-survives");
  jyt_llvm_release_value_ptr(input); jyt_llvm_release_value_ptr(flag);
  check(out->kind==JYT_STRING && !strcmp(out->as.string_value,branch&&!take?"other":"original"),"return-outlives-caller-and-ingress");
  jyt_llvm_release_value_ptr(out); discharged();
}
int main(void) {
  jyt_runtime_init();
  for (int n=0;n<1000;n++) {
    text_case(0,0); text_case(1,0); text_case(1,1);
    JytValue *input=hey_llvm_string_value(HEY_SDS_ARG("abc"));
    JytValue *length=export_string_length(input);
    check(length->kind==JYT_INT && length->as.int_value==3,"length-preserves-string-value");
    jyt_llvm_release_value_ptr(length); discharged();
    JytValue *nil=export_string_nil(input);
    check(nil->kind==JYT_NIL,"nil-result");
    jyt_llvm_release_value_ptr(nil); jyt_llvm_release_value_ptr(input); discharged();
    JytValue *number=jyt_llvm_float_value(3.5);
    JytValue *half=export_float(number);
    check(number->kind==JYT_FLOAT && number->as.float_value==3.5,"float-input-borrowed");
    jyt_llvm_release_value_ptr(number);
    check(half->kind==JYT_FLOAT && fabs(half->as.float_value-1.75)<1e-12,"float-result-tag-and-value");
    jyt_llvm_release_value_ptr(half);
    check(raw_float(-2.75)==-2.75,"raw-double-ABI");
  }
  jyt_runtime_shutdown();
  printf("export-ingress-native=PASS iterations=1000 string_conversions=%lu discharged=%lu\n",made,freed);
  return 0;
}
