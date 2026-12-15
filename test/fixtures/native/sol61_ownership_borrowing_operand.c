#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

/* The compiled cells take the source path as a Hey String parameter, so it is an SDS String. */
static const char *source_text;
static HeyValue *borrowed[4], *field_boxes[16], *reader_boxes[16];
static char *raw_copies[16];
static long field_made, field_retired, reader_made, reader_retired;
static long raw_made, raw_retired;
static HeyValue *track_box(HeyValue **slots, HeyValue *value, long *made) {
  for (int i=0; i<16; ++i) if (!slots[i]) {
    slots[i]=value; ++*made; return value;
  }
  fputs("RED: borrowing operand owners accumulated\n",stderr); exit(1);
}
HeyValue *sol61_ownership_int(long value) {
  return track_box(field_boxes, hey_llvm_int_value(value), &field_made);
}
HeyValue *sol61_ownership_read(HeyValue *node, HeyValue *field) {
  return track_box(reader_boxes, hey_llvm_compiler_node_read_value(node,field), &reader_made);
}
HeyValue *sol61_ownership_read_index(HeyValue *node, long field) {
  return track_box(reader_boxes, hey_llvm_compiler_node_read_index_value(node,field), &reader_made);
}
char *sol61_ownership_raw(HeyValue *value) {
  char *text=hey_llvm_value_to_raw_string_cstr(value);
  for (int i=0; i<16; ++i) if (!raw_copies[i]) {
    raw_copies[i]=text; ++raw_made; return text;
  }
  fputs("RED: raw borrowing operand owners accumulated\n",stderr); exit(1);
}
void sol61_ownership_release_box(HeyValue *value) {
  if (!value) return;
  for (int i=0; i<4; ++i) if (value==borrowed[i]) {
    fputs("RED: borrowing consumer freed caller boxed input\n",stderr); exit(1);
  }
  for (int i=0; i<16; ++i) {
    if (field_boxes[i]==value) { field_boxes[i]=NULL; ++field_retired; }
    if (reader_boxes[i]==value) { reader_boxes[i]=NULL; ++reader_retired; }
  }
  hey_llvm_release_value_ptr(value);
}
void sol61_ownership_release_raw(char *text) {
  if (!text) return;
  for (int i=0; i<16; ++i) if (raw_copies[i]==text) {
    raw_copies[i]=NULL; ++raw_retired; hey_llvm_release_string_ptr(text); return;
  }
  fputs("RED: borrowing consumer freed borrowed or unknown raw input\n",stderr); exit(1);
}
const char *sol61_ownership_identity(const char *text) { return text; }
static int sol61_ownership_check(const char *name, long result, long expected) {
  if (result!=expected) {
    fprintf(stderr,"RED: %s scalar answer expected=%ld got=%ld\n",name,expected,result); return 1;
  }
  if (field_made!=field_retired || reader_made!=reader_retired || raw_made!=raw_retired) {
    fprintf(stderr,"RED: %s retains borrowing operands field=%ld/%ld reader=%ld/%ld raw=%ld/%ld\n",
            name,field_made,field_retired,reader_made,reader_retired,raw_made,raw_retired); return 1;
  }
  return 0;
}
#include "sol61_ownership_cells.h"
int main(int argc, char **argv) {
  const char *selected=argc>1?argv[1]:"all";
  long iterations=argc>2?strtol(argv[2],NULL,10):10000;
  if (iterations<=0) return 2;
  hey_runtime_init();
  source_text=HEY_SDS("xx/stdlib/ownership.hey");
  HeyValue *legacy=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"kind\":\"fn\",\"source\":\"xx/stdlib/ownership.hey\",\"line\":1,\"text\":\"fn probe()\",\"name\":\"probe\",\"params\":[],\"param_types\":[],\"return_type\":\"\",\"private\":false,\"body\":[]}"));
  borrowed[0]=hey_llvm_compiler_node_from_legacy_value(legacy);
  hey_llvm_release_value_ptr(legacy);
  borrowed[1]=hey_llvm_string_value((HeySds){source_text});
  borrowed[2]=hey_llvm_int_value(1);
  for (long i=0; i<iterations; ++i)
    if (sol61_ownership_run_cells(selected,borrowed[0],borrowed[1],source_text,borrowed[2])) return 1;
  if (strcmp(borrowed[1]->as.string_value,source_text) || borrowed[2]->as.int_value!=1) return 2;
  for (int i=0; i<3; ++i) hey_llvm_release_value_ptr(borrowed[i]);
  struct rusage usage;
  if (getrusage(RUSAGE_SELF,&usage)) return 2;
  long rss=usage.ru_maxrss;
#ifndef __APPLE__
  rss*=1024;
#endif
  printf("sol61_ownership=PASS cell=%s iterations=%ld field=%ld/%ld reader=%ld/%ld raw=%ld/%ld max_rss=%ld borrowed=preserved\n",
         selected,iterations,field_made,field_retired,reader_made,reader_retired,raw_made,raw_retired,rss);
  hey_runtime_shutdown(); return 0;
}
