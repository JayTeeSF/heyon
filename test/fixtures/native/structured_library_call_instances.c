#include "../../../runtime/hey_runtime_bundle.c"
#ifndef LIBRARY_DEFAULT
#error "Verified physical symbols are required"
#endif
extern HeyStr LIBRARY_DEFAULT(HeyStr);
extern HeyStr LIBRARY_REORDERED(HeyStr, HeyStr);
extern HeyStr LIBRARY_TYPED(HeyStr);
extern HeyStr LIBRARY_BASE(HeyStr);
static size_t cases;
static int exercise(int operation, const char *bytes, size_t length, int borrowed) {
  static const char suffix[]="\0tail-with-counted-data";
  static const char fallback[]="-default";
  const size_t tail_length=operation==0?sizeof fallback-1:operation==1?sizeof suffix-1:0;
  char expected[512];
  if(length+tail_length>sizeof expected)return 1;
  memcpy(expected,bytes,length);
  if(tail_length)memcpy(expected+length,operation==0?fallback:suffix,tail_length);
  HeyStr owner=hey_str_from_bytes(bytes,length),tail=hey_str_from_bytes(suffix,sizeof suffix-1);
  HeyStr input=borrowed?hey_str_borrow_bytes(hey_str_data(&owner),length):owner;
  HeyStr second=borrowed?hey_str_borrow_bytes(hey_str_data(&tail),sizeof suffix-1):tail;
  HeyFrameCleanup *frame=hey_thread_errors.frames;
  HeyStr result=operation==0?LIBRARY_DEFAULT(input):operation==1?LIBRARY_REORDERED(input,second):operation==2?LIBRARY_TYPED(input):LIBRARY_BASE(input);
  if(hey_thread_errors.frames!=frame)return 2;
  if(hey_str_length(&owner)!=length||memcmp(hey_str_data(&owner),bytes,length))return 3;
  hey_str_release(&owner);hey_str_release(&tail);
  if(hey_str_length(&result)!=length+tail_length||memcmp(hey_str_data(&result),expected,length+tail_length))return 4;
  if(hey_str_length(&result)>HEY_STR_INLINE_MAX && (hey_str_class(&result)!=HEY_STR_OWNED||hey_sds_refs(hey_str_data(&result))!=1))return 5;
  hey_str_release(&result);cases++;return 0;
}
int main(void) {
  hey_runtime_init();
  const char small[]="s\0x";
  const char long_text[]="a long owned input with counted\0middle and trailing bytes";
  const char *values[]={"",small,long_text};
  const size_t lengths[]={0,sizeof small-1,sizeof long_text-1};
  for(int repeat=0;repeat<100;repeat++)for(int value=0;value<3;value++)for(int borrowed=0;borrowed<2;borrowed++)for(int op=0;op<4;op++) {
    int error=exercise(op,values[value],lengths[value],borrowed);
    if(error){fprintf(stderr,"library instance case failed op=%d borrowed=%d value=%d error=%d\n",op,borrowed,value,error);return 80+error;}
  }
  hey_runtime_shutdown();
  printf("library instances PASS cases=%zu\n",cases);return 0;
}
