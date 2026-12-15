#include "hey_runtime.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern HeyValue *hey_llvm_float_value(double);
extern HeyValue *export_string(HeyValue *);
extern HeyValue *export_string_branch(HeyValue *, HeyValue *);
extern HeyValue *export_string_length(HeyValue *);
extern HeyValue *export_string_nil(HeyValue *);
extern HeyValue *export_float(HeyValue *);
extern double raw_float(double);
extern char *hey_test_real_to_raw(HeyValue *);
extern void hey_test_real_string_release(char *);
static char *active[16];
static unsigned long made, freed;
char *hey_llvm_value_to_raw_string_cstr(HeyValue *value) {
  char *out = hey_test_real_to_raw(value);
  for (int i=0;i<16;i++) if (!active[i]) { active[i]=out; made++; return out; }
  fprintf(stderr,"ingress-registry-overflow\n"); exit(18);
}
void hey_llvm_release_string_ptr(char *value) {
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
  HeyValue *input=hey_llvm_string_value(HEY_SDS_ARG("original"));
  HeyValue *flag=hey_llvm_bool_value(take);
  HeyValue *out=branch ? export_string_branch(input,flag) : export_string(input);
  check(input->kind==HEY_STRING && !strcmp(input->as.string_value,"original"),"caller-box-survives");
  hey_llvm_release_value_ptr(input); hey_llvm_release_value_ptr(flag);
  check(out->kind==HEY_STRING && !strcmp(out->as.string_value,branch&&!take?"other":"original"),"return-outlives-caller-and-ingress");
  hey_llvm_release_value_ptr(out); discharged();
}
int main(void) {
  hey_runtime_init();
  for (int n=0;n<1000;n++) {
    text_case(0,0); text_case(1,0); text_case(1,1);
    HeyValue *input=hey_llvm_string_value(HEY_SDS_ARG("abc"));
    HeyValue *length=export_string_length(input);
    check(length->kind==HEY_INT && length->as.int_value==3,"length-preserves-string-value");
    hey_llvm_release_value_ptr(length); discharged();
    HeyValue *nil=export_string_nil(input);
    check(nil->kind==HEY_NIL,"nil-result");
    hey_llvm_release_value_ptr(nil); hey_llvm_release_value_ptr(input); discharged();
    HeyValue *number=hey_llvm_float_value(3.5);
    HeyValue *half=export_float(number);
    check(number->kind==HEY_FLOAT && number->as.float_value==3.5,"float-input-borrowed");
    hey_llvm_release_value_ptr(number);
    check(half->kind==HEY_FLOAT && fabs(half->as.float_value-1.75)<1e-12,"float-result-tag-and-value");
    hey_llvm_release_value_ptr(half);
    check(raw_float(-2.75)==-2.75,"raw-double-ABI");
  }
  hey_runtime_shutdown();
  printf("export-ingress-native=PASS iterations=1000 string_conversions=%lu discharged=%lu\n",made,freed);
  return 0;
}
