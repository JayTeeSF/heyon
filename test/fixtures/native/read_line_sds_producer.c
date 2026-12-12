/* Observe the real producer's copies, without changing production instrumentation. */
#include <stdlib.h>
#include <string.h>
static int observing;
static size_t observed_copies, observed_mallocs, observed_reallocs;
static void *first_copy_destination;
static void *observe_copy(void *to, const void *from, size_t n) {
  if (observing && n == 173) { if (!observed_copies) first_copy_destination=to; observed_copies++; }
  return memcpy(to, from, n);
}
static void *observe_malloc(size_t n) { if (observing) observed_mallocs++; return malloc(n); }
static void *observe_realloc(void *p, size_t n) { if (observing) observed_reallocs++; return realloc(p,n); }
#undef memcpy
#define memcpy observe_copy
#define malloc observe_malloc
#define realloc observe_realloc
#include "../../../runtime/jyt_runtime_bundle.c"
#undef memcpy
#undef malloc
#undef realloc
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "This cohort requires the configured host OpenSSL headers"
#endif

static int failures, checks;
static void check(int ok, const char *name) {
  checks++; failures += !ok; printf("%s=%s\n",name,ok?"PASS":"FAIL");
}
static JytValue *field(JytValue *record, const char *key) {
  return record && record->kind==JYT_JSON ? jyt_json_find_value(record->as.json_value,key) : NULL;
}
static JytValue file_input(const char *bytes, size_t n) {
  FILE *file=tmpfile(); if (!file || fwrite(bytes,1,n,file)!=n) abort(); rewind(file);
  return jyt_io_handle_value_take(jyt_io_handle_new(JYT_IO_FILE,fileno(file),file,"fixture"));
}
static JytValue fd_input(const char *bytes, size_t n, int buffered, int *writer) {
  int fds[2]; if(pipe(fds) || write(fds[1],bytes,n)!=(ssize_t)n) abort();
  *writer=fds[1]; FILE *file=buffered?fdopen(fds[0],"r"):NULL;
  return jyt_io_handle_value_take(jyt_io_handle_new(JYT_IO_FILE,fds[0],file,"pipe fixture"));
}
static void line_result(JytValue *result,const char *bytes,size_t n,int ok,int eof,const char *code,const char *name) {
  JytValue *success=field(result,"ok"),*value=field(result,"value"),*data=field(value,"data");
  JytValue *count=field(value,"count"),*end=field(value,"eof"),*reason=field(result,"code");
  check(success && success->kind==JYT_BOOL && success->as.bool_value==ok &&
    data && data->kind==JYT_STRING && jyt_string_value_length(data)==n &&
    (!n || !memcmp(jyt_string_value_data(data),bytes,n)) &&
    count && count->kind==JYT_INT && count->as.int_value==(long)n &&
    end && end->kind==JYT_BOOL && end->as.bool_value==eof &&
    reason && jyt_string_value_length(reason)==strlen(code) &&
    !memcmp(jyt_string_value_data(reason),code,strlen(code)),name);
}
static void ordinary(const char *bytes,size_t n,int newline) {
  char *input=malloc(n+1);memcpy(input,bytes,n);input[n]='\n';
  JytValue handle=file_input(input,n+(newline?1:0));
  JytValue result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int((long)n+10));
  char name[80];snprintf(name,sizeof(name),"file-%zu-%s",n,newline?"newline":"eof");
  line_result(&result,bytes,n,1,!newline,"ok",name);
  JytValue *data=field(field(&result,"value"),"data");
  JytValue saved=jyt_value_clone(*data);jyt_value_release(result);
  result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(10));
  line_result(&result,"",0,1,1,"ok","following-eof");
  check(jyt_string_value_length(&saved)==n && (!n || !memcmp(jyt_string_value_data(&saved),bytes,n)),"saved-line-survives-next-read");
  if(n>12) check(jyt_str_class(&saved.as.str)==JYT_STR_OWNED &&
    jyt_sds_refs(jyt_string_value_data(&saved))==1 &&
    !jyt_string_backing_in_region(jyt_sds_header(jyt_string_value_data(&saved))),"saved-line-single-heap-owner");
  jyt_value_release(saved);jyt_value_release(result);jyt_value_release(handle);free(input);
}
typedef struct { JytTlsState state; const unsigned char *bytes; size_t n, at; int fail; } FakeTls;
static void tls_release(JytTlsState *state) { (void)state; }
static ssize_t tls_read(JytTlsState *state,unsigned char *out,size_t n) {
  FakeTls *s=(FakeTls *)state; if(s->at==s->n) return s->fail?-1:0;
  if(n>s->n-s->at)n=s->n-s->at;memcpy(out,s->bytes+s->at,n);s->at+=n;return (ssize_t)n;
}
static const JytTlsSessionOps tls_ops={.release=tls_release,.read=tls_read};
static JytValue tls_input(const char *bytes,size_t n,int fail) {
  FakeTls *state=calloc(1,sizeof(*state));state->state.ops=&tls_ops;state->bytes=(const unsigned char *)bytes;state->n=n;state->fail=fail;
  JytIoHandle *h=jyt_io_handle_new(JYT_IO_TLS,0,NULL,"TLS read callback fixture");h->tls_state=&state->state;
  return jyt_io_handle_value_take(h);
}
int main(void) {
  jyt_runtime_init();
  char text[174];memset(text,'x',173);text[173]='\n';
  JytValue handle=file_input(text,sizeof(text));
  observing=1;JytValue result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(256));observing=0;
  printf("producer-173 copies=%zu mallocs=%zu reallocs=%zu\n",observed_copies,observed_mallocs,observed_reallocs);
  check(observed_copies==1,"one-owned-producer-copy");
  check(jyt_string_value_data(field(field(&result,"value"),"data"))==first_copy_destination,"producer-backing-transferred");
  line_result(&result,text,173,1,0,"ok","observed-line-content");jyt_value_release(result);jyt_value_release(handle);
  ordinary("",0,1);ordinary("",0,0);ordinary("x",1,1);ordinary("abcdefghijkl",12,1);ordinary("abcdefghijklm",13,1);
  ordinary("a\0b\r",4,1);ordinary("no newline",10,0);
  size_t long_n=3*JYT_IO_READ_AHEAD+137;char *long_text=malloc(long_n);for(size_t i=0;i<long_n;i++)long_text[i]=(char)('a'+i%23);
  ordinary(long_text,long_n,1);free(long_text);
  for(int buffered=0;buffered<2;buffered++) {
    int writer;handle=fd_input("pipe\n",5,buffered,&writer);
    result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(20));
    line_result(&result,"pipe",4,1,0,"ok",buffered?"FILE-pipe-writer-still-open":"fd-pipe-writer-still-open");
    close(writer);jyt_value_release(result);jyt_value_release(handle);
  }
  handle=file_input("abc\nZ",5);result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(3));
  line_result(&result,"abc",3,0,0,"line_too_long","limit-preserves-partial");jyt_value_release(result);
  result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(3));line_result(&result,"",0,1,0,"ok","limit-does-not-consume-newline");jyt_value_release(result);
  result=jyt_stream_read_until_builtin(jyt_value_clone(handle),jyt_int('Z'),jyt_int(20));
  JytValue *value=field(&result,"value"),*data=field(value,"data"),*found=field(value,"delimiter_found");
  check(data && data->kind==JYT_BYTES && data->as.bytes_value.length==1 && data->as.bytes_value.data[0]=='Z' && found && found->as.bool_value,"read-until-owned-Bytes");
  jyt_value_release(result);jyt_value_release(handle);
  for(int fail=0;fail<2;fail++) {
    handle=tls_input("partial",7,fail);result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(20));
    line_result(&result,"partial",7,!fail,!fail,fail?"stream_read_failed":"ok",fail?"TLS-callback-partial-error":"TLS-callback-eof");
    handle.as.io_handle_value->fd=-1;jyt_value_release(result);jyt_value_release(handle);
  }
  handle=file_input("one\ntwo",7);result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(20));jyt_value_release(result);
  result=jyt_file_tell_builtin(jyt_value_clone(handle));value=field(&result,"value");check(value&&value->kind==JYT_INT&&value->as.int_value==4,"tell-drains-read-ahead");jyt_value_release(result);
  result=jyt_file_seek_builtin(jyt_value_clone(handle),jyt_int(0),jyt_string("start"));jyt_value_release(result);
  result=jyt_stream_read_builtin(jyt_value_clone(handle),jyt_int(2));data=field(field(&result,"value"),"data");check(data&&data->kind==JYT_BYTES&&data->as.bytes_value.length==2&&!memcmp(data->as.bytes_value.data,"on",2),"mixed-seek-read");jyt_value_release(result);
  result=jyt_stream_close_builtin(jyt_value_clone(handle));jyt_value_release(result);
  result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(20));value=field(&result,"ok");check(value&&!value->as.bool_value,"closed-stream");jyt_value_release(result);jyt_value_release(handle);
  handle=file_input("three",5);result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(0));value=field(&result,"code");check(value&&jyt_string_value_length(value)==18&&!memcmp(jyt_string_value_data(value),"invalid_line_limit",18),"invalid-limit");jyt_value_release(result);jyt_value_release(handle);
  void *region=jyt_region_push();handle=file_input(text,sizeof(text));
  result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(256));
  JytValue saved=jyt_value_clone(*field(field(&result,"value"),"data"));
  jyt_value_release(result);jyt_value_release(handle);jyt_region_pop(region);
  check(jyt_string_value_length(&saved)==173 && !memcmp(jyt_string_value_data(&saved),text,173) &&
    !jyt_string_backing_in_region(jyt_sds_header(jyt_string_value_data(&saved))),"line-kept-past-active-region");jyt_value_release(saved);
  const char pieces[]="long station name;long second field\n";
  handle=file_input(pieces,sizeof(pieces)-1);result=hey_stream_read_line_builtin(jyt_value_clone(handle),jyt_int(100));
  JytValue split=jyt_split_builtin(jyt_value_clone(*field(field(&result,"value"),"data")),jyt_string(";"));
  jyt_value_release(result);jyt_value_release(handle);
  check(split.kind==JYT_ARRAY && split.as.array_value->count==2 &&
    jyt_str_class(&split.as.array_value->values[0].as.str)==JYT_STR_OWNED &&
    jyt_str_class(&split.as.array_value->values[1].as.str)==JYT_STR_OWNED &&
    !memcmp(jyt_string_value_data(&split.as.array_value->values[0]),"long station name",17) &&
    !memcmp(jyt_string_value_data(&split.as.array_value->values[1]),"long second field",17),"split-array-owns-escaping-pieces");jyt_value_release(split);
  for(int fail=0;fail<2;fail++) {
    handle=tls_input("partial",7,fail);result=jyt_stream_read_until_builtin(jyt_value_clone(handle),jyt_int('\n'),jyt_int(20));
    data=field(field(&result,"value"),"data");value=field(&result,"ok");
    check(value&&value->as.bool_value==!fail&&data&&data->kind==JYT_BYTES&&data->as.bytes_value.length==7&&!memcmp(data->as.bytes_value.data,"partial",7),fail?"read-until-Bytes-partial-error":"read-until-Bytes-eof");
    handle.as.io_handle_value->fd=-1;jyt_value_release(result);jyt_value_release(handle);
  }
  handle=file_input("limit",5);result=jyt_stream_read_until_builtin(jyt_value_clone(handle),jyt_int('\n'),jyt_int(3));
  data=field(field(&result,"value"),"data");value=field(&result,"code");check(value&&jyt_string_value_length(value)==15&&!memcmp(jyt_string_value_data(value),"frame_too_large",15)&&data&&data->kind==JYT_BYTES&&data->as.bytes_value.length==3,"read-until-Bytes-limit");jyt_value_release(result);jyt_value_release(handle);
  JytValue *handle_box=jyt_llvm_box_value(file_input("boxed\n",6)),*limit_box=jyt_llvm_int_value(20);
  JytValue *result_box=jyt_llvm_stream_read_line_value(handle_box,limit_box);
  line_result(result_box,"boxed",5,1,0,"ok","canonical-borrowed-boxed-entry");
  jyt_llvm_release_value_ptr(result_box);jyt_llvm_release_value_ptr(limit_box);jyt_llvm_release_value_ptr(handle_box);
  jyt_runtime_shutdown();printf("read-line checks=%d failures=%d\n",checks,failures);return failures?1:0;
}
