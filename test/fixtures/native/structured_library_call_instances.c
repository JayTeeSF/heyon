#include "../../../runtime/jyt_runtime_bundle.c"
#ifndef LIBRARY_DEFAULT
#error "Verified physical symbols are required"
#endif
extern JytStr LIBRARY_DEFAULT(JytStr);
extern JytStr LIBRARY_REORDERED(JytStr, JytStr);
extern JytStr LIBRARY_TYPED(JytStr);
extern JytStr LIBRARY_BASE(JytStr);
static size_t cases;
static int exercise(int operation, const char *bytes, size_t length, int borrowed) {
  static const char suffix[]="\0tail-with-counted-data";
  static const char fallback[]="-default";
  const size_t tail_length=operation==0?sizeof fallback-1:operation==1?sizeof suffix-1:0;
  char expected[512];
  if(length+tail_length>sizeof expected)return 1;
  memcpy(expected,bytes,length);
  if(tail_length)memcpy(expected+length,operation==0?fallback:suffix,tail_length);
  JytStr owner=jyt_str_from_bytes(bytes,length),tail=jyt_str_from_bytes(suffix,sizeof suffix-1);
  JytStr input=borrowed?jyt_str_borrow_bytes(jyt_str_data(&owner),length):owner;
  JytStr second=borrowed?jyt_str_borrow_bytes(jyt_str_data(&tail),sizeof suffix-1):tail;
  JytFrameCleanup *frame=jyt_thread_errors.frames;
  JytStr result=operation==0?LIBRARY_DEFAULT(input):operation==1?LIBRARY_REORDERED(input,second):operation==2?LIBRARY_TYPED(input):LIBRARY_BASE(input);
  if(jyt_thread_errors.frames!=frame)return 2;
  if(jyt_str_length(&owner)!=length||memcmp(jyt_str_data(&owner),bytes,length))return 3;
  jyt_str_release(&owner);jyt_str_release(&tail);
  if(jyt_str_length(&result)!=length+tail_length||memcmp(jyt_str_data(&result),expected,length+tail_length))return 4;
  if(jyt_str_length(&result)>JYT_STR_INLINE_MAX && (jyt_str_class(&result)!=JYT_STR_OWNED||jyt_sds_refs(jyt_str_data(&result))!=1))return 5;
  jyt_str_release(&result);cases++;return 0;
}
int main(void) {
  jyt_runtime_init();
  const char small[]="s\0x";
  const char long_text[]="a long owned input with counted\0middle and trailing bytes";
  const char *values[]={"",small,long_text};
  const size_t lengths[]={0,sizeof small-1,sizeof long_text-1};
  for(int repeat=0;repeat<100;repeat++)for(int value=0;value<3;value++)for(int borrowed=0;borrowed<2;borrowed++)for(int op=0;op<4;op++) {
    int error=exercise(op,values[value],lengths[value],borrowed);
    if(error){fprintf(stderr,"library instance case failed op=%d borrowed=%d value=%d error=%d\n",op,borrowed,value,error);return 80+error;}
  }
  jyt_runtime_shutdown();
  printf("library instances PASS cases=%zu\n",cases);return 0;
}
