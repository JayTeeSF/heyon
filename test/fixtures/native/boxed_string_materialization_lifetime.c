#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

#define MESSAGE_LITERAL "snow 雪 \"quoted\" café"
static const char *message=MESSAGE_LITERAL;
static JytValue *protected_boxes[8], *boxes[64];
static char *raw[64];
static long box_made,box_retired,raw_made,raw_retired;
extern char *hey_llvm_value_to_raw_string_cstr(JytValue *);
extern void jyt_llvm_release_string_ptr(char *);
extern JytValue *jyt_llvm_add_value(JytValue *,JytValue *);
extern char *hey_llvm_format_fixed_string(long,long);
static JytValue *track_box(JytValue *value) {
  for (int i=0;i<64;++i) if (!boxes[i]) { boxes[i]=value; ++box_made; return value; }
  fputs("RED: boxed materialization owners accumulated\n",stderr); exit(1);
}
static char *track_raw(char *value) {
  for (int i=0;i<64;++i) if (!raw[i]) { raw[i]=value; ++raw_made; return value; }
  fputs("RED: raw materialization owners accumulated\n",stderr); exit(1);
}
JytValue *materialization_read(JytValue *node,long field) {
  return track_box(hey_llvm_compiler_node_read_index_value(node,field));
}
JytValue *materialization_property(JytValue *node,const char *key) {
  return track_box(jyt_llvm_json_get_key_value(node,key));
}
JytValue *materialization_dot(JytValue *node,const char *key) {
  return track_box(jyt_llvm_json_dot_property_value(node,key));
}
JytValue *materialization_index(JytValue *node,long index) {
  return track_box(jyt_llvm_json_get_index_value(node,index));
}
JytValue *materialization_borrowed_index(JytValue *node,long index) {
  JytValue *value=jyt_llvm_json_get_index_borrowed_value(node,index);
  protected_boxes[4]=value; return value;
}
JytValue *materialization_string(JytSds text) { return track_box(hey_llvm_string_value(text)); }
/* A counted String literal is built by jyt_llvm_string_range_value since 782ecc1a3. */
JytValue *materialization_range(const char *text,size_t length) { return track_box(jyt_llvm_string_range_value(text,length)); }
JytValue *materialization_provider(void) { return materialization_string(HEY_SDS_ARG(MESSAGE_LITERAL)); }
JytValue *materialization_add(JytValue *left,JytValue *right) { return track_box(jyt_llvm_add_value(left,right)); }
char *materialization_raw(JytValue *value) { return track_raw(hey_llvm_value_to_raw_string_cstr(value)); }
char *materialization_concat(const char *left,const char *right) { return track_raw(jyt_llvm_concat_string(left,right)); }
char *materialization_format(long value,long places) { return track_raw(hey_llvm_format_fixed_string(value,places)); }
void materialization_release_box(JytValue *value) {
  if (!value) return;
  for (int i=0;i<8;++i) if (value==protected_boxes[i]) {
    fputs("RED: materialization freed borrowed caller input\n",stderr); exit(1);
  }
  for (int i=0;i<64;++i) if (boxes[i]==value) { boxes[i]=NULL; ++box_retired; break; }
  jyt_llvm_release_value_ptr(value);
}
void materialization_release_raw(char *text) {
  if (!text) return;
  for (int i=0;i<64;++i) if (raw[i]==text) {
    raw[i]=NULL; ++raw_retired; jyt_llvm_release_string_ptr(text); return;
  }
  fputs("RED: materialization freed unowned raw caller input\n",stderr); exit(1);
}
long materialization_sink(const char *text) {
  if (strcmp(text,message) && (strncmp(text,"prefix:",7) || strcmp(text+7,message))) {
    fputs("RED: materialization changed String content\n",stderr); exit(1);
  }
  return (long)strlen(text);
}
#include "materialization_cells.h"
int main(int argc,char **argv) {
  long iterations=argc>1?strtol(argv[1],NULL,10):10000;
  if (iterations<=0) return 2;
  jyt_runtime_init();
  JytValue *legacy=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"kind\":\"fn\",\"source\":\"lifetime.jyt\",\"line\":1,\"text\":\"fn probe()\",\"name\":\"snow 雪 \\\"quoted\\\" café\",\"params\":[],\"param_types\":[],\"return_type\":\"\",\"private\":false,\"body\":[]}"));
  JytValue *node=hey_llvm_compiler_node_from_legacy_value(legacy);
  jyt_llvm_release_value_ptr(legacy);
  JytValue *held=hey_llvm_string_value(HEY_SDS_ARG(MESSAGE_LITERAL));
  JytValue *fields=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"item\":\"snow 雪 \\\"quoted\\\" café\"}"));
  JytValue *items=hey_llvm_json_parse_cstr(HEY_SDS_ARG("[\"snow 雪 \\\"quoted\\\" café\"]"));
  protected_boxes[0]=node; protected_boxes[1]=held;
  protected_boxes[2]=fields; protected_boxes[3]=items;
  for (long i=0;i<iterations;++i) if (materialization_run_cells(node,held,JYT_SDS(MESSAGE_LITERAL),fields,items)) return 1;
  if (strcmp(held->as.string_value,message) || jyt_llvm_json_len_i64(items)!=1 || !hey_llvm_json_has_key_i64(fields,JYT_SDS("item"))) return 2;
  jyt_llvm_release_value_ptr(node); jyt_llvm_release_value_ptr(held);
  jyt_llvm_release_value_ptr(fields); jyt_llvm_release_value_ptr(items);
  struct rusage usage; if (getrusage(RUSAGE_SELF,&usage)) return 2;
  long rss=usage.ru_maxrss;
#ifndef __APPLE__
  rss*=1024;
#endif
  printf("boxed_string_materialization=PASS iterations=%ld boxes=%ld/%ld raw=%ld/%ld max_rss=%ld borrowed=preserved UTF8\n",iterations,box_made,box_retired,raw_made,raw_retired,rss);
  jyt_runtime_shutdown(); return 0;
}
