#include "provider_runtime.c"
#include "provider_symbol.h"
#include <stdio.h>
#include <string.h>
extern JytStr PROVIDER(JytStr);
static int same(JytStr value, const char *bytes, size_t size) {
  return jyt_str_length(&value)==size && memcmp(jyt_str_data(&value),bytes,size)==0;
}
int main(void) {
  jyt_runtime_init();
  const char long_text[]="long borrowed provider String with\0counted suffix and UTF8 \xc3\xa9";
  const char short_text[]="s\0t";
  for(int i=0;i<1000;i++) {
    const char *bytes=(i&1)?long_text:short_text;
    size_t size=(i&1)?sizeof(long_text)-1:sizeof(short_text)-1;
    JytStr original=jyt_str_from_bytes(bytes,size);
    JytStr result=PROVIDER(original);
    if(!same(original,bytes,size)||!same(result,bytes,size))return 92;
    if(i&2) {
#ifndef WITHDRAW_PROVIDER_RESULT_RELEASE
      jyt_str_release(&result);
#endif
      if(!same(original,bytes,size))return 93;
      jyt_str_release(&original);
    } else {
      jyt_str_release(&original);
      if(!same(result,bytes,size))return 94;
#ifndef WITHDRAW_PROVIDER_RESULT_RELEASE
      jyt_str_release(&result);
#endif
    }
  }
  jyt_runtime_shutdown();
  if(!provider_births||provider_births!=provider_retirements) {
    fprintf(stderr,"provider backing census not balanced births=%llu retired=%llu\n",provider_births,provider_retirements);
    return 91;
  }
  printf("provider PASS backings=%llu retired=%llu live=0\n",provider_births,provider_retirements);
  return 0;
}
