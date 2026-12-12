#include "jyt_runtime.h"
#include <string.h>
#include <stdio.h>
int main(int argc,char **argv){
 if(argc!=2)return 19;jyt_runtime_init();
 for(int i=0;i<2000;i++){
  JytValue *in=jyt_llvm_string_range_value("a\0b",3),*codec=jyt_llvm_string_range_value("utf-8",5);
  if(!strcmp(argv[1],"encoding-nul")){jyt_llvm_release_value_ptr(codec);codec=jyt_llvm_string_range_value("utf-8\0ignored",13);}
  if(!strcmp(argv[1],"encoding-bool")){jyt_value_release(*codec);*codec=jyt_bool(1);}
  if(!strcmp(argv[1],"receiver-int")){jyt_value_release(*in);*in=jyt_int(7);}
  JytValue *out=jyt_llvm_bytes_encoding_value(in,codec);
  if(in->kind!=JYT_STRING||in->as.str.length!=3||memcmp(jyt_str_data(&in->as.str),"a\0b",3))return 20;
  jyt_llvm_release_value_ptr(in);jyt_llvm_release_value_ptr(codec);
  if(!out||out->kind!=JYT_BYTES||out->as.bytes_value.length!=3||memcmp(out->as.bytes_value.data,"a\0b",3))return 21;
  jyt_llvm_release_value_ptr(out);
 }
 jyt_runtime_shutdown();puts("bytes-from-text=PASS iterations=2000 borrowed-inputs=yes full-bytes=yes");return 0;
}
