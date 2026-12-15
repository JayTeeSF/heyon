#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
static HeyValue *live[16], *borrowed[2];
static long made, retired;
static HeyValue *track(HeyValue *value) {
  for (int i=0;i<16;++i) if (!live[i]) { live[i]=value; ++made; return value; }
  fputs("RED: length operand allocations retained\n",stderr); exit(1);
}
HeyValue *length_track_read(HeyValue *node,long field) {
  (void)node; (void)field;
  return track(hey_llvm_json_parse_cstr(HEY_SDS_ARG("[1,2,3]")));
}
HeyValue *length_provider(void) { return track(hey_llvm_json_parse_cstr(HEY_SDS_ARG("[1,2,3]"))); }
HeyValue *length_track_property(HeyValue *node,const char *key) {
  return track(hey_llvm_json_get_key_value(node,key));
}
HeyValue *length_track_keys(HeyValue *node) { return track(hey_llvm_json_keys_value(node)); }
void length_track_release(HeyValue *value) {
  if (!value) return;
  if (value==borrowed[0] || value==borrowed[1]) {
    fputs("RED: borrowing length freed caller input\n",stderr); exit(1);
  }
  for (int i=0;i<16;++i) if (live[i]==value) { live[i]=NULL; ++retired; break; }
  hey_llvm_release_value_ptr(value);
}
#include "length_cells.h"
int main(int argc,char **argv) {
  long n=argc>1?strtol(argv[1],NULL,10):10000;
  hey_runtime_init();
  borrowed[0]=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"items\":[1,2,3]}"));
  borrowed[1]=hey_llvm_json_parse_cstr(HEY_SDS_ARG("[[1,2,3],1,2]"));
  for (long i=0;i<n;++i) if (length_run_cells(borrowed[0],borrowed[1])) return 1;
  if (hey_llvm_json_len_i64(borrowed[1])!=3 || !hey_llvm_json_has_key_i64(borrowed[0],HEY_SDS("items"))) return 2;
  hey_llvm_release_value_ptr(borrowed[0]); hey_llvm_release_value_ptr(borrowed[1]);
  struct rusage usage; if (getrusage(RUSAGE_SELF,&usage)) return 3;
  long rss=usage.ru_maxrss;
#ifndef __APPLE__
  rss*=1024;
#endif
  printf("length_lifetime=PASS iterations=%ld made=%ld retired=%ld max_rss=%ld borrowed=preserved\n",n,made,retired,rss);
  hey_runtime_shutdown(); return 0;
}
