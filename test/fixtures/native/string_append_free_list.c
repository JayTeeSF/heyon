#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
extern JytStr hey_fn_sequence(JytStr, JytStr);
extern JytStr hey_fn_loop_sequence(JytStr, JytStr);
extern JytStr hey_fn_alias_sequence(JytStr, JytStr);
extern JytStr hey_fn_empty_pool(JytStr, JytStr);
extern long long hey_append_probe_backings_live(void);
extern unsigned long long hey_append_probe_backings_created(void);
extern unsigned long long hey_append_probe_backings_retired(void);
static const char suffix[] = "first sufficiently long literalsecond sufficiently long literalthird sufficiently long literal";
static int same(JytStr *s, const char *bytes, size_t n) {
  return jyt_str_length(s) == n && !memcmp(jyt_str_data(s), bytes, n);
}
static size_t append(char *out, size_t at, const char *bytes, size_t n) {
  memcpy(out + at, bytes, n); return at + n;
}
static int64_t exercise(void) {
  const size_t sizes[] = {0,1,12,13,97};
  char a[97],b[97],expected[1024];
  for (size_t i=0;i<97;i++) { a[i]=(char)(i%31); b[i]=(char)(i+2); }
  for (int repeat=0;repeat<100;repeat++) for (size_t k=0;k<5;k++) {
    size_t n=sizes[k];
    JytStr input=jyt_str_from_bytes(a,n),piece=jyt_str_borrow_bytes(b,n);
    long long live=hey_append_probe_backings_live();
    for (int mode=0;mode<4;mode++) {
      size_t length=0;
      if (mode==2) { length=append(expected,length,a,n); length=append(expected,length,b,n); }
      length=append(expected,length,a,n);
      for (int j=0;j<(mode==3?2:3);j++) length=append(expected,length,b,n);
      if (mode!=3) length=append(expected,length,suffix,sizeof(suffix)-1);
      JytStr result= mode==0 ? hey_fn_sequence(input,piece) :
        mode==1 ? hey_fn_loop_sequence(input,piece) :
        mode==2 ? hey_fn_alias_sequence(input,piece) : hey_fn_empty_pool(input,piece);
      if (!same(&result,expected,length)) return 10+mode;
      jyt_str_release(&result);
      if (!same(&input,a,n)||!same(&piece,b,n)) return 20+mode;
      if (n>12&&jyt_sds_refs(jyt_str_data(&input))!=1) return 30+mode;
      if (hey_append_probe_backings_live()!=live) return 40+mode;
    }
    jyt_str_release(&input);
    if (hey_append_probe_backings_live()!=0) return 50;
  }
  return 0;
}
int main(void) {
  jyt_runtime_init(); int code=(int)jyt_runtime_run_entry(exercise); jyt_runtime_shutdown();
  printf("append_free_list code=%d calls=2000 backings_created=%llu retired=%llu live=%lld\n",code,
    hey_append_probe_backings_created(),hey_append_probe_backings_retired(),hey_append_probe_backings_live());
  return code;
}
