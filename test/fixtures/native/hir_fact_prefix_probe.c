#include "jyt_runtime.h"
#include "hey_compiler_nodes.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>

/* Diagnostic links exact generated functions; no replacement compiler code. */
extern JytValue *hey_f5_337(JytValue *, const char *, long, JytValue *);
extern JytValue *hey_f5_339(JytValue *, const char *, long, JytValue *);
static char *read_input(const char *path) {
  FILE *f=fopen(path,"rb"); if (!f) exit(2);
  if (fseek(f,0,SEEK_END)) exit(2);
  long size=ftell(f); if (size<0 || size>32*1024*1024) exit(2);
  rewind(f); char *text=malloc((size_t)size+1); if (!text) exit(2);
  if (fread(text,1,(size_t)size,f)!=(size_t)size) exit(2);
  text[size]=0; fclose(f); return text;
}
int main(int argc,char **argv) {
  if (argc!=3 && argc!=4) return 2;
  jyt_runtime_init();
  char *text=read_input(argv[1]);
  JytSds cache_text=jyt_sds_from_cstr(text); free(text);
  JytValue *cache=hey_llvm_json_parse_cstr(cache_text); jyt_sds_release(cache_text.data);
  JytValue *legacy=jyt_llvm_json_get_key_value(cache,JYT_SDS("tree"));
  JytValue *tree=hey_llvm_compiler_node_from_legacy_value(legacy);
  jyt_llvm_release_value_ptr(legacy);
  JytValue *forms=hey_llvm_compiler_node_read_index_value(tree,3);
  JytValue *source_value=jyt_llvm_json_get_key_value(cache,JYT_SDS("source"));
  char *source=hey_llvm_value_to_raw_string_cstr(source_value);
  jyt_llvm_release_value_ptr(source_value);
  JytValue *seed=hey_llvm_json_parse_cstr(HEY_SDS_ARG("{}"));
  long count=strtol(argv[2],NULL,10);
  for (long i=0;i<count;++i) {
    char key[80]; snprintf(key,sizeof key,"@canon-expr:diagnostic|%ld",i);
    JytSds key_text=jyt_sds_from_cstr(key);
    JytValue *key_value=hey_llvm_string_value(key_text); jyt_sds_release(key_text.data);
    JytValue *fact=hey_llvm_string_value(HEY_SDS_ARG("canonical-fact-prefix"));
    JytValue *next=hey_llvm_json_put_value_take_collection(seed,key_value,fact);
    jyt_llvm_release_value_ptr(seed); seed=next;
    jyt_llvm_release_value_ptr(key_value); jyt_llvm_release_value_ptr(fact);
  }
  if (jyt_llvm_json_len_i64(seed)!=count) {
    fputs("invalid diagnostic prefix construction\n",stderr); return 2;
  }
  struct rusage usage; getrusage(RUSAGE_SELF,&usage);
  printf("input forms=%ld prefix=%ld peak_rss=%ld\n",jyt_llvm_json_len_i64(forms),count,usage.ru_maxrss); fflush(stdout);
  JytValue *names=hey_f5_337(forms,source,0,seed);
  if (jyt_llvm_json_len_i64(seed)!=count) return 3;
  getrusage(RUSAGE_SELF,&usage);
  printf("names facts=%ld peak_rss=%ld caller_seed=preserved\n",jyt_llvm_json_len_i64(names),usage.ru_maxrss); fflush(stdout);
  JytValue *types=NULL;
  if (argc==4) {
    types=jyt_llvm_value_clone_ptr(names);
    long prior=usage.ru_maxrss;
    for (long i=0;i<jyt_llvm_json_len_i64(forms);++i) {
      JytValue *form=jyt_llvm_json_get_index_value(forms,i);
      JytValue *single=hey_llvm_json_parse_cstr(HEY_SDS_ARG("[]"));
      jyt_llvm_json_push_value_owned(single,form);
      JytValue *next=hey_f5_339(single,source,0,types);
      jyt_llvm_release_value_ptr(types); types=next;
      getrusage(RUSAGE_SELF,&usage);
      if (usage.ru_maxrss-prior>16*1024*1024) {
        JytValue *name=hey_llvm_compiler_node_read_index_value(form,11);
        char *label=hey_llvm_value_to_raw_string_cstr(name);
        printf("refine index=%ld name=%s peak_rss=%ld\n",i,label,usage.ru_maxrss); fflush(stdout);
        jyt_llvm_release_string_ptr(label); jyt_llvm_release_value_ptr(name);
        prior=usage.ru_maxrss;
      }
      jyt_llvm_release_value_ptr(single); jyt_llvm_release_value_ptr(form);
    }
  } else {
    types=hey_f5_339(forms,source,0,names);
  }
  getrusage(RUSAGE_SELF,&usage);
  printf("refined facts=%ld peak_rss=%ld\n",jyt_llvm_json_len_i64(types),usage.ru_maxrss); fflush(stdout);
  jyt_llvm_release_value_ptr(types); jyt_llvm_release_value_ptr(names);
  jyt_llvm_release_value_ptr(seed); jyt_llvm_release_string_ptr(source);
  jyt_llvm_release_value_ptr(forms); jyt_llvm_release_value_ptr(tree);
  jyt_llvm_release_value_ptr(cache); jyt_runtime_shutdown(); return 0;
}
