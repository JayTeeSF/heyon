#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JytValue *owned[4], *borrowed[4];
static long created, released;

JytValue *collection_track_read(JytValue *node, long field) {
  (void)node;
  JytValue *value = field == 3 ? hey_llvm_json_parse_cstr(HEY_SDS_ARG("{}")) :
                   hey_llvm_string_value(field == 11 ? HEY_SDS_ARG("key") : HEY_SDS_ARG("value"));
  for (int i=0; i<4; ++i) if (!owned[i]) {
    owned[i]=value; ++created; return value;
  }
  fputs("RED: previous owned collection operand leaked\n", stderr); exit(1);
}
void collection_track_release(JytValue *value) {
  for (int i=0; i<4; ++i) if (value && value == borrowed[i]) {
    fputs("RED: borrowed collection operand consumed\n", stderr); exit(1);
  }
  for (int i=0; i<4; ++i) if (value && value == owned[i]) {
    owned[i]=NULL; ++released; break;
  }
  jyt_llvm_release_value_ptr(value);
}
static int collection_check_result(JytValue *result) {
  JytValue *value=jyt_llvm_json_get_key_value(result,JYT_SDS("key"));
  int correct=value->kind==JYT_STRING && !strcmp(value->as.string_value,"value");
  jyt_llvm_release_value_ptr(value);
  if (!correct) fputs("RED: collection value changed or escaped owner was freed\n",stderr);
  return correct;
}
#include "collection_cells.h"
int main(void) {
  jyt_runtime_init();
  borrowed[0]=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{}"));
  borrowed[1]=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{}"));
  borrowed[2]=hey_llvm_string_value(HEY_SDS_ARG("key"));
  borrowed[3]=hey_llvm_string_value(HEY_SDS_ARG("value"));
  for (long i=0; i<10000; ++i) {
    if (collection_run_cells(borrowed[0], borrowed[1], borrowed[2], borrowed[3])) return 1;
    if (created != released) { fputs("RED: owned collection operand remains live\n", stderr); return 1; }
    JytValue *absent=jyt_llvm_json_get_key_value(borrowed[0],JYT_SDS("key"));
    if (absent->kind != JYT_NIL) { fputs("RED: update mutated an aliased borrowed receiver\n",stderr); return 1; }
    jyt_llvm_release_value_ptr(absent);
    if (strcmp(borrowed[2]->as.string_value,"key") || strcmp(borrowed[3]->as.string_value,"value")) return 1;
  }
  for (int i=0; i<4; ++i) jyt_llvm_release_value_ptr(borrowed[i]);
  printf("collection_operand_lifetime=PASS created=%ld released=%ld borrowed=preserved\n",created,released);
  return 0;
}
