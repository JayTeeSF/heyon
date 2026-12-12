#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

#define ARGUMENT_MESSAGE "ownership 雪"
static const char *message=ARGUMENT_MESSAGE;
#define MESSAGE_SDS HEY_SDS_ARG(ARGUMENT_MESSAGE)
static JytValue *node_input,*held_input,*boxes[32];
static char *raw[32];
static long box_made,box_retired,raw_made,raw_retired;
extern char *hey_llvm_value_to_raw_string_cstr(JytValue *);
extern void jyt_llvm_release_string_ptr(char *);
static JytValue *argument_track_box(JytValue *value) {
  for (int i=0;i<32;++i) if (!boxes[i]) { boxes[i]=value; ++box_made; return value; }
  fputs("RED: user-call boxed argument owners accumulated\n",stderr); exit(1);
}
static char *argument_track_raw(char *value) {
  for (int i=0;i<32;++i) if (!raw[i]) { raw[i]=value; ++raw_made; return value; }
  fputs("RED: user-call raw argument owners accumulated\n",stderr); exit(1);
}
JytValue *argument_read(JytValue *node,long field) {
  return argument_track_box(hey_llvm_compiler_node_read_index_value(node,field));
}
JytValue *argument_boxed_provider(void) {
  return argument_track_box(hey_llvm_string_value(MESSAGE_SDS));
}
char *argument_raw(JytValue *value) {
  return argument_track_raw(hey_llvm_value_to_raw_string_cstr(value));
}
/* Real independent raw allocation fulfills the carried result-ownership ABI. */
char *argument_owned_result(const char *text) {
  if (strcmp(text,message)) { fputs("RED: user-call argument content changed\n",stderr); exit(1); }
  return argument_track_raw(jyt_llvm_concat_string(text,JYT_SDS("")));
}
void argument_release_box(JytValue *value) {
  if (!value) return;
  if (value==node_input || value==held_input) {
    fputs("RED: user-call released borrowed caller box\n",stderr); exit(1);
  }
  for (int i=0;i<32;++i) if (boxes[i]==value) { boxes[i]=NULL; ++box_retired; break; }
  jyt_llvm_release_value_ptr(value);
}
void argument_release_raw(char *value) {
  if (!value) return;
  for (int i=0;i<32;++i) if (raw[i]==value) {
    raw[i]=NULL; ++raw_retired; jyt_llvm_release_string_ptr(value); return;
  }
  fputs("RED: user-call released borrowed or already-retired raw String\n",stderr); exit(1);
}
static int argument_result_is_owned(const char *value) {
  for (int i=0;i<32;++i) if (raw[i]==value) return 1;
  return 0;
}
#include "argument_cells.h"
int main(int argc,char **argv) {
  long count=argc>1?strtol(argv[1],NULL,10):10000;
  if (count<=0) return 2;
  jyt_runtime_init();
  JytValue *legacy=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"kind\":\"fn\",\"source\":\"argument.jyt\",\"line\":1,\"text\":\"fn probe()\",\"name\":\"ownership 雪\",\"params\":[],\"param_types\":[],\"return_type\":\"\",\"private\":false,\"body\":[]}"));
  node_input=hey_llvm_compiler_node_from_legacy_value(legacy);
  jyt_llvm_release_value_ptr(legacy);
  held_input=hey_llvm_string_value(MESSAGE_SDS);
  for (long i=0;i<count;++i) if (argument_run_cells(node_input,held_input,JYT_SDS(ARGUMENT_MESSAGE),i==0)) return 1;
  if (strcmp(held_input->as.string_value,message)) return 2;
  jyt_llvm_release_value_ptr(held_input); jyt_llvm_release_value_ptr(node_input);
  struct rusage usage; if (getrusage(RUSAGE_SELF,&usage)) return 2;
  long rss=usage.ru_maxrss;
#ifndef __APPLE__
  rss*=1024;
#endif
  printf("user_call_argument_consumer=PASS iterations=%ld boxes=%ld/%ld raw=%ld/%ld max_rss=%ld result-owner=preserved borrowed=preserved UTF8\n",count,box_made,box_retired,raw_made,raw_retired,rss);
  jyt_runtime_shutdown(); return 0;
}
