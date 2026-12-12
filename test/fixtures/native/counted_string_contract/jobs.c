#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static JytValue work(JytValue payload) {return jyt_json_get(payload,jyt_string("value"));}
static long field_int(JytValue value,const char *name) {JytValue out=jyt_json_get(jyt_value_clone(value),jyt_string(name));long n=out.kind==JYT_INT ? out.as.int_value:-1;jyt_value_release(out);return n;}
static int field_bool(JytValue value,const char *name) {JytValue out=jyt_json_get(jyt_value_clone(value),jyt_string(name));int n=out.kind==JYT_BOOL ? out.as.bool_value:-1;jyt_value_release(out);return n;}
static void check(JytValue job,JytValue key,long value,long expected_id,int duplicate,long expected_value) {
 JytValue expected_key=jyt_value_clone(key);
 JytValue payload=jyt_json_put_key(jyt_json_empty_object(),"idempotency_key",key);
 payload=jyt_json_put_key(payload,"value",jyt_int(value));
 JytValue alias=jyt_value_clone(payload);
 JytValue receipt=jyt_jobs_named_enqueue_builtin(jyt_value_clone(job),payload);
 if(field_int(receipt,"id")!=expected_id || field_bool(receipt,"duplicate")!=duplicate || field_bool(receipt,"accepted")!=1) {fprintf(stderr,"receipt id=%ld expected=%ld duplicate=%d expected=%d\n",field_int(receipt,"id"),expected_id,field_bool(receipt,"duplicate"),duplicate);exit(17);}
 JytValue result=jyt_jobs_named_result_builtin(jyt_value_clone(job),jyt_value_clone(receipt),jyt_int(2000));
 if(field_bool(result,"ok")!=1 || field_int(result,"value")!=expected_value) {fprintf(stderr,"result=%ld expected=%ld\n",field_int(result,"value"),expected_value);exit(18);}
 JytValue saved=jyt_json_get(jyt_value_clone(alias),jyt_string("value"));
 if(saved.kind!=JYT_INT || saved.as.int_value!=value)exit(19);
 JytValue saved_key=jyt_json_get(jyt_value_clone(alias),jyt_string("idempotency_key"));
 if(!jyt_value_equal_borrowed(saved_key,expected_key))exit(20);
 jyt_value_release(saved_key);jyt_value_release(expected_key);
 jyt_value_release(saved);jyt_value_release(alias);jyt_value_release(result);jyt_value_release(receipt);
}
static JytValue str(const char *s,size_t n) {return jyt_string_from_range(s,n);}
int main(int argc,char **argv) {
 if(argc!=3)return 2;
 int prune=!strcmp(argv[1],"prune");
 int replay=!strcmp(argv[1],"replay"),legacy=strncmp(argv[1],"legacy",6)==0,legacy_replay=!strcmp(argv[1],"legacy-replay");
 jyt_runtime_init();
 JytValue job=hey_jobs_define_worker("CountedJob","counted_worker",work,1,1,1,0,32,0,64,8,0,0,prune ? 2:64,argv[2],4,NULL,NULL,0,0);
if(prune) {
 check(job,str("A\0B",3),11,1,0,11);
 check(job,str("A\0C",3),22,2,0,22);
 check(job,str("A\0D",3),33,3,0,33);
 check(job,str("A\0B",3),44,4,0,44);
} else if(legacy) {

  check(job,jyt_string("ordinary"),101,1,legacy_replay,101);
  check(job,jyt_int(7),202,2,legacy_replay,202);
  check(job,jyt_string("7"),303,3,legacy_replay,303);
  if(legacy_replay)check(job,str("A\0B",3),404,4,0,404);
 } else {
  check(job,str("A\0B",3),11,1,replay,11);
  check(job,str("A\0B",3),999,1,1,11);
  check(job,str("A\0C",3),22,2,replay,22);
  check(job,jyt_string("A"),33,3,replay,33);
  check(job,str("\0A",2),44,4,replay,44);
  check(job,str("\0B",2),55,5,replay,55);
  check(job,jyt_string("7"),66,6,replay,66);
  check(job,jyt_int(7),77,7,replay,77);
  check(job,jyt_string("s:literal"),88,8,replay,88);
  long base=replay ? 13:9;
  check(job,jyt_string(""),91,base,0,91);
  check(job,jyt_string(""),92,base+1,0,92);
  check(job,jyt_nil(),93,base+2,0,93);
  check(job,jyt_nil(),94,base+3,0,94);
 }
 JytValue stopped=jyt_jobs_named_stop_builtin(jyt_value_clone(job));jyt_value_release(stopped);jyt_value_release(job);jyt_runtime_shutdown();printf("job-counted=%s PASS\n",argv[1]);return 0;
}
