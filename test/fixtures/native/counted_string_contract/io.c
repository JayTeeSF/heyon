#define _POSIX_C_SOURCE 200809L
#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
static void need(int ok,const char *s){if(!ok){fprintf(stderr,"counted-io: %s\n",s);exit(17);}}
static JytValue text(const char*p,size_t n){JytValue*b=jyt_llvm_string_range_value(p,n);JytValue v=jyt_value_clone(*b);jyt_llvm_release_value_ptr(b);return v;}
static void bytes(JytValue v,const char*p,size_t n){need(v.kind==JYT_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.string_value,p,n)),"full payload bytes");jyt_value_release(v);}
static int probing(void){jyt_runtime_error_silence_push();return hey_runtime_error_probe_begin();}
static void rejected(int before){need(hey_runtime_error_probe_end(before),"boundary reports an error");jyt_runtime_error_silence_pop();need(strstr(jyt_runtime_last_error_message(),"NUL")!=NULL,"clear NUL diagnostic");}
static void sentinel(const char*path){FILE*f=fopen(path,"rb");need(f!=NULL,"sentinel exists");char data[32]={0};size_t n=fread(data,1,sizeof(data),f);fclose(f);need(n==8&&!memcmp(data,"sentinel",8),"no external effect on rejection");}
int main(int argc,char **argv){need(argc==2,"one mode");jyt_runtime_init();
 if(!strcmp(argv[1],"output")){JytValue v=text("a\0b",3);jyt_print(v);jyt_says(v);jyt_warn(v);jyt_value_release(v);jyt_says(jyt_int(5));jyt_runtime_shutdown();return 0;}
 if(!strcmp(argv[1],"output_cr")){JytValue v=text("A\rB",3),w=text("C\r\nD",4);jyt_print(v);jyt_warn(w);jyt_value_release(v);jyt_value_release(w);jyt_runtime_shutdown();return 0;}
 if(!strcmp(argv[1],"file")){
  char path[]="/tmp/hey-counted-io.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private file");close(fd);
  JytValue p=jyt_string(path),v=text("a\0b",3);hey_write(p,v);bytes(jyt_read(p),"a\0b",3);jyt_log(p,v);bytes(jyt_read(p),"a\0ba\0b\n",7);jyt_value_release(v);jyt_value_release(p);unlink(path);
 } else if(!strcmp(argv[1],"range_lines")){
  char path[]="/tmp/hey-counted-lines.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private counted file");need(write(fd,"A\0B\r\n\0C\n",8)==8,"seed counted lines");close(fd);
  bytes(jyt_read_range_builtin(jyt_string(path),jyt_int(1),jyt_int(4)),"\0B\r\n",4);
  JytValue p=jyt_string(path);JytValue lines=jyt_lines_builtin(p);jyt_value_release(p);JytValue n=jyt_json_len(jyt_value_clone(lines));need(n.kind==JYT_INT&&n.as.int_value==2,"line count through embedded zero");jyt_value_release(n);
  bytes(jyt_json_get(jyt_value_clone(lines),jyt_int(0)),"A\0B",3);bytes(jyt_json_get(jyt_value_clone(lines),jyt_int(1)),"\0C",2);jyt_value_release(lines);unlink(path);
 } else if(!strcmp(argv[1],"boundary")){
  char path[]="/tmp/hey-counted-boundary.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private sentinel");need(write(fd,"sentinel",8)==8,"sentinel write");close(fd);
  char bad[512];size_t n=strlen(path);memcpy(bad,path,n);memcpy(bad+n,"\0suffix",7);JytValue p=text(bad,n+7),v=jyt_string("changed");int before=probing();hey_write(p,v);rejected(before);sentinel(path);jyt_value_release(p);
  p=jyt_string(path);JytValue mode=text("wb\0ab",5);before=probing();jyt_write_mode(p,v,mode);rejected(before);sentinel(path);jyt_value_release(mode);
  JytValue raw=text("a\0b",3);before=probing();char*result=hey_llvm_value_to_raw_string_cstr(&raw);rejected(before);need(result==NULL,"raw adapter has no shortened result");bytes(jyt_value_clone(raw),"a\0b",3);jyt_value_release(raw);
  raw=jyt_string("valid-dynamic-data");result=hey_llvm_value_to_raw_string_cstr(&raw);need(result&&!strcmp(result,"valid-dynamic-data"),"ordinary dynamic C string accepted");jyt_llvm_release_string_ptr(result);jyt_value_release(raw);
  jyt_value_release(v);jyt_value_release(p);unlink(path);
 } else if(!strcmp(argv[1],"process")){
  char path[]="/tmp/hey-counted-process.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private process sentinel");need(write(fd,"sentinel",8)==8,"sentinel write");close(fd);
  char command[1024];int n=snprintf(command,sizeof(command),"printf changed > %s",path);need(n>0,"command");command[n]=0;memcpy(command+n+1,"suffix",6);
  JytValue cmd=text(command,(size_t)n+7);int before=probing();JytValue out=jyt_command_builtin(cmd);rejected(before);jyt_value_release(out);sentinel(path);
  JytValue args=jyt_json_empty_array();args=jyt_json_push(args,jyt_string("/bin/sh"));args=jyt_json_push(args,jyt_string("-c"));args=jyt_json_push(args,jyt_string(command));
  JytValue env=jyt_json_put(jyt_json_empty_object(),text("KEY\0other",9),jyt_string("value"));before=probing();out=jyt_command_env_argv_builtin(env,jyt_value_clone(args));rejected(before);jyt_value_release(out);sentinel(path);
  env=jyt_json_put(jyt_json_empty_object(),jyt_string("KEY"),text("value\0other",11));before=probing();out=jyt_command_env_argv_builtin(env,jyt_value_clone(args));rejected(before);jyt_value_release(out);sentinel(path);
  jyt_value_release(args);unlink(path);
 } else if(!strcmp(argv[1],"parsers")){
  JytValue v=text("61\0ff",5);int before=probing();JytValue out=hey_from_hex_builtin(jyt_value_clone(v));rejected(before);need(out.kind==JYT_NIL,"hex NUL not accepted as prefix");jyt_value_release(out);bytes(v,"61\0ff",5);
  v=text("1\0 trailing",11);before=probing();out=hey_json_parse(v);rejected(before);need(out.kind==JYT_NIL,"JSON NUL not accepted as prefix");jyt_value_release(out);
  JytValue codec=text("utf-8\0suffix",12);v=jyt_bytes_from_parts((const unsigned char *)"a\0b",3);before=probing();out=jyt_text_builtin2(v,jyt_value_clone(codec));rejected(before);need(out.kind==JYT_NIL,"full encoding name validated");jyt_value_release(out);jyt_value_release(codec);
 } else if(!strcmp(argv[1],"capture")){
  JytValue args=jyt_json_empty_array();args=jyt_json_push(args,jyt_string("/bin/sh"));args=jyt_json_push(args,jyt_string("-c"));args=jyt_json_push(args,jyt_string("printf 'A\\000B'; printf 'C\\000D' >&2"));
  JytValue out=jyt_command_argv_builtin(jyt_value_clone(args));bytes(jyt_json_get_key(jyt_value_clone(out),"stdout"),"A\0B",3);bytes(jyt_json_get_key(jyt_value_clone(out),"stderr"),"C\0D",3);jyt_value_release(out);
  out=jyt_command_env_argv_builtin(jyt_json_empty_object(),jyt_value_clone(args));bytes(jyt_json_get_key(jyt_value_clone(out),"stdout"),"A\0B",3);bytes(jyt_json_get_key(jyt_value_clone(out),"stderr"),"C\0D",3);jyt_value_release(out);jyt_value_release(args);
 } else if(!strcmp(argv[1],"network")){
  for(int timed=0;timed<2;timed++){
   int fds[2];need(pipe(fds)==0,"local pipe");JytValue connection=jyt_json_put(jyt_json_empty_object(),jyt_string("fd"),jyt_int(fds[1]));JytValue payload=text("a\0b",3);
   JytValue *out=timed ? jyt_llvm_net_write_all_timeout_boxed_value(&connection,&payload,1000) : jyt_llvm_net_write_all_boxed_value(&connection,&payload);JytValue ok=jyt_json_get_key(jyt_value_clone(*out),"ok");need(ok.kind==JYT_BOOL&&ok.as.bool_value,"write succeeds");jyt_value_release(ok);jyt_llvm_release_value_ptr(out);char data[4]={0};need(read(fds[0],data,4)==3&&!memcmp(data,"a\0b",3),"full network payload bytes");bytes(jyt_value_clone(payload),"a\0b",3);jyt_value_release(payload);jyt_value_release(connection);close(fds[0]);close(fds[1]);
  }
  int fds[2];need(pipe(fds)==0,"read pipe");need(write(fds[1],"a\0b",3)==3,"seed payload");JytValue connection=jyt_json_put(jyt_json_empty_object(),jyt_string("fd"),jyt_int(fds[0]));JytValue out=jyt_net_read_some_builtin(connection,jyt_int(3));JytValue body=jyt_json_get_key(out,"value");bytes(jyt_json_get_key(body,"data"),"a\0b",3);close(fds[0]);close(fds[1]);
 } else need(0,"known mode");jyt_runtime_shutdown();puts("counted-io=PASS");return 0;
}
