#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static HeyValue work(HeyValue payload) {return hey_json_get(payload,hey_string("value"));}
static long field_int(HeyValue value,const char *name) {HeyValue out=hey_json_get(hey_value_clone(value),hey_string(name));long n=out.kind==HEY_INT ? out.as.int_value:-1;hey_value_release(out);return n;}
static int field_bool(HeyValue value,const char *name) {HeyValue out=hey_json_get(hey_value_clone(value),hey_string(name));int n=out.kind==HEY_BOOL ? out.as.bool_value:-1;hey_value_release(out);return n;}
static void check(HeyValue job,HeyValue key,long value,long expected_id,int duplicate,long expected_value) {
 HeyValue expected_key=hey_value_clone(key);
 HeyValue payload=hey_json_put_key(hey_json_empty_object(),"idempotency_key",key);
 payload=hey_json_put_key(payload,"value",hey_int(value));
 HeyValue alias=hey_value_clone(payload);
 HeyValue receipt=hey_jobs_named_enqueue_builtin(hey_value_clone(job),payload);
 if(field_int(receipt,"id")!=expected_id || field_bool(receipt,"duplicate")!=duplicate || field_bool(receipt,"accepted")!=1) {fprintf(stderr,"receipt id=%ld expected=%ld duplicate=%d expected=%d\n",field_int(receipt,"id"),expected_id,field_bool(receipt,"duplicate"),duplicate);exit(17);}
 HeyValue result=hey_jobs_named_result_builtin(hey_value_clone(job),hey_value_clone(receipt),hey_int(2000));
 if(field_bool(result,"ok")!=1 || field_int(result,"value")!=expected_value) {fprintf(stderr,"result=%ld expected=%ld\n",field_int(result,"value"),expected_value);exit(18);}
 HeyValue saved=hey_json_get(hey_value_clone(alias),hey_string("value"));
 if(saved.kind!=HEY_INT || saved.as.int_value!=value)exit(19);
 HeyValue saved_key=hey_json_get(hey_value_clone(alias),hey_string("idempotency_key"));
 if(!hey_value_equal_borrowed(saved_key,expected_key))exit(20);
 hey_value_release(saved_key);hey_value_release(expected_key);
 hey_value_release(saved);hey_value_release(alias);hey_value_release(result);hey_value_release(receipt);
}
static HeyValue str(const char *s,size_t n) {return hey_string_from_range(s,n);}
int main(int argc,char **argv) {
 if(argc!=3)return 2;
 int prune=!strcmp(argv[1],"prune");
 int replay=!strcmp(argv[1],"replay"),legacy=strncmp(argv[1],"legacy",6)==0,legacy_replay=!strcmp(argv[1],"legacy-replay");
 hey_runtime_init();
 HeyValue job=hey_jobs_define_worker("CountedJob","counted_worker",work,1,1,1,0,32,0,64,8,0,0,prune ? 2:64,argv[2],4,NULL,NULL,0,0);
if(prune) {
 check(job,str("A\0B",3),11,1,0,11);
 check(job,str("A\0C",3),22,2,0,22);
 check(job,str("A\0D",3),33,3,0,33);
 check(job,str("A\0B",3),44,4,0,44);
} else if(legacy) {

  check(job,hey_string("ordinary"),101,1,legacy_replay,101);
  check(job,hey_int(7),202,2,legacy_replay,202);
  check(job,hey_string("7"),303,3,legacy_replay,303);
  if(legacy_replay)check(job,str("A\0B",3),404,4,0,404);
 } else {
  check(job,str("A\0B",3),11,1,replay,11);
  check(job,str("A\0B",3),999,1,1,11);
  check(job,str("A\0C",3),22,2,replay,22);
  check(job,hey_string("A"),33,3,replay,33);
  check(job,str("\0A",2),44,4,replay,44);
  check(job,str("\0B",2),55,5,replay,55);
  check(job,hey_string("7"),66,6,replay,66);
  check(job,hey_int(7),77,7,replay,77);
  check(job,hey_string("s:literal"),88,8,replay,88);
  long base=replay ? 13:9;
  check(job,hey_string(""),91,base,0,91);
  check(job,hey_string(""),92,base+1,0,92);
  check(job,hey_nil(),93,base+2,0,93);
  check(job,hey_nil(),94,base+3,0,94);
 }
 HeyValue stopped=hey_jobs_named_stop_builtin(hey_value_clone(job));hey_value_release(stopped);hey_value_release(job);hey_runtime_shutdown();printf("job-counted=%s PASS\n",argv[1]);return 0;
}
