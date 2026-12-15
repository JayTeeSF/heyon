#define _POSIX_C_SOURCE 200809L
#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
static void need(int ok,const char *s){if(!ok){fprintf(stderr,"counted-io: %s\n",s);exit(17);}}
static HeyValue text(const char*p,size_t n){HeyValue*b=hey_llvm_string_range_value(p,n);HeyValue v=hey_value_clone(*b);hey_llvm_release_value_ptr(b);return v;}
static void bytes(HeyValue v,const char*p,size_t n){need(v.kind==HEY_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.string_value,p,n)),"full payload bytes");hey_value_release(v);}
static int probing(void){hey_runtime_error_silence_push();return hey_runtime_error_probe_begin();}
static void rejected(int before){need(hey_runtime_error_probe_end(before),"boundary reports an error");hey_runtime_error_silence_pop();need(strstr(hey_runtime_last_error_message(),"NUL")!=NULL,"clear NUL diagnostic");}
static void sentinel(const char*path){FILE*f=fopen(path,"rb");need(f!=NULL,"sentinel exists");char data[32]={0};size_t n=fread(data,1,sizeof(data),f);fclose(f);need(n==8&&!memcmp(data,"sentinel",8),"no external effect on rejection");}
int main(int argc,char **argv){need(argc==2,"one mode");hey_runtime_init();
 if(!strcmp(argv[1],"output")){HeyValue v=text("a\0b",3);hey_print(v);hey_says(v);hey_warn(v);hey_value_release(v);hey_says(hey_int(5));hey_runtime_shutdown();return 0;}
 if(!strcmp(argv[1],"output_cr")){HeyValue v=text("A\rB",3),w=text("C\r\nD",4);hey_print(v);hey_warn(w);hey_value_release(v);hey_value_release(w);hey_runtime_shutdown();return 0;}
 if(!strcmp(argv[1],"file")){
  char path[]="/tmp/hey-counted-io.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private file");close(fd);
  HeyValue p=hey_string(path),v=text("a\0b",3);hey_write(p,v);bytes(hey_read(p),"a\0b",3);hey_log(p,v);bytes(hey_read(p),"a\0ba\0b\n",7);hey_value_release(v);hey_value_release(p);unlink(path);
 } else if(!strcmp(argv[1],"range_lines")){
  char path[]="/tmp/hey-counted-lines.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private counted file");need(write(fd,"A\0B\r\n\0C\n",8)==8,"seed counted lines");close(fd);
  bytes(hey_read_range_builtin(hey_string(path),hey_int(1),hey_int(4)),"\0B\r\n",4);
  HeyValue p=hey_string(path);HeyValue lines=hey_lines_builtin(p);hey_value_release(p);HeyValue n=hey_json_len(hey_value_clone(lines));need(n.kind==HEY_INT&&n.as.int_value==2,"line count through embedded zero");hey_value_release(n);
  bytes(hey_json_get(hey_value_clone(lines),hey_int(0)),"A\0B",3);bytes(hey_json_get(hey_value_clone(lines),hey_int(1)),"\0C",2);hey_value_release(lines);unlink(path);
 } else if(!strcmp(argv[1],"boundary")){
  char path[]="/tmp/hey-counted-boundary.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private sentinel");need(write(fd,"sentinel",8)==8,"sentinel write");close(fd);
  char bad[512];size_t n=strlen(path);memcpy(bad,path,n);memcpy(bad+n,"\0suffix",7);HeyValue p=text(bad,n+7),v=hey_string("changed");int before=probing();hey_write(p,v);rejected(before);sentinel(path);hey_value_release(p);
  p=hey_string(path);HeyValue mode=text("wb\0ab",5);before=probing();hey_write_mode(p,v,mode);rejected(before);sentinel(path);hey_value_release(mode);
  HeyValue raw=text("a\0b",3);before=probing();char*result=hey_llvm_value_to_raw_string_cstr(&raw);rejected(before);need(result==NULL,"raw adapter has no shortened result");bytes(hey_value_clone(raw),"a\0b",3);hey_value_release(raw);
  raw=hey_string("valid-dynamic-data");result=hey_llvm_value_to_raw_string_cstr(&raw);need(result&&!strcmp(result,"valid-dynamic-data"),"ordinary dynamic C string accepted");hey_llvm_release_string_ptr(result);hey_value_release(raw);
  hey_value_release(v);hey_value_release(p);unlink(path);
 } else if(!strcmp(argv[1],"process")){
  char path[]="/tmp/hey-counted-process.XXXXXX";int fd=mkstemp(path);need(fd>=0,"private process sentinel");need(write(fd,"sentinel",8)==8,"sentinel write");close(fd);
  char command[1024];int n=snprintf(command,sizeof(command),"printf changed > %s",path);need(n>0,"command");command[n]=0;memcpy(command+n+1,"suffix",6);
  HeyValue cmd=text(command,(size_t)n+7);int before=probing();HeyValue out=hey_command_builtin(cmd);rejected(before);hey_value_release(out);sentinel(path);
  HeyValue args=hey_json_empty_array();args=hey_json_push(args,hey_string("/bin/sh"));args=hey_json_push(args,hey_string("-c"));args=hey_json_push(args,hey_string(command));
  HeyValue env=hey_json_put(hey_json_empty_object(),text("KEY\0other",9),hey_string("value"));before=probing();out=hey_command_env_argv_builtin(env,hey_value_clone(args));rejected(before);hey_value_release(out);sentinel(path);
  env=hey_json_put(hey_json_empty_object(),hey_string("KEY"),text("value\0other",11));before=probing();out=hey_command_env_argv_builtin(env,hey_value_clone(args));rejected(before);hey_value_release(out);sentinel(path);
  hey_value_release(args);unlink(path);
 } else if(!strcmp(argv[1],"parsers")){
  HeyValue v=text("61\0ff",5);int before=probing();HeyValue out=hey_from_hex_builtin(hey_value_clone(v));rejected(before);need(out.kind==HEY_NIL,"hex NUL not accepted as prefix");hey_value_release(out);bytes(v,"61\0ff",5);
  v=text("1\0 trailing",11);before=probing();out=hey_json_parse(v);rejected(before);need(out.kind==HEY_NIL,"JSON NUL not accepted as prefix");hey_value_release(out);
  HeyValue codec=text("utf-8\0suffix",12);v=hey_bytes_from_parts((const unsigned char *)"a\0b",3);before=probing();out=hey_text_builtin2(v,hey_value_clone(codec));rejected(before);need(out.kind==HEY_NIL,"full encoding name validated");hey_value_release(out);hey_value_release(codec);
 } else if(!strcmp(argv[1],"capture")){
  HeyValue args=hey_json_empty_array();args=hey_json_push(args,hey_string("/bin/sh"));args=hey_json_push(args,hey_string("-c"));args=hey_json_push(args,hey_string("printf 'A\\000B'; printf 'C\\000D' >&2"));
  HeyValue out=hey_command_argv_builtin(hey_value_clone(args));bytes(hey_json_get_key(hey_value_clone(out),"stdout"),"A\0B",3);bytes(hey_json_get_key(hey_value_clone(out),"stderr"),"C\0D",3);hey_value_release(out);
  out=hey_command_env_argv_builtin(hey_json_empty_object(),hey_value_clone(args));bytes(hey_json_get_key(hey_value_clone(out),"stdout"),"A\0B",3);bytes(hey_json_get_key(hey_value_clone(out),"stderr"),"C\0D",3);hey_value_release(out);hey_value_release(args);
 } else if(!strcmp(argv[1],"network")){
  for(int timed=0;timed<2;timed++){
   int fds[2];need(pipe(fds)==0,"local pipe");HeyValue connection=hey_json_put(hey_json_empty_object(),hey_string("fd"),hey_int(fds[1]));HeyValue payload=text("a\0b",3);
   HeyValue *out=timed ? hey_llvm_net_write_all_timeout_boxed_value(&connection,&payload,1000) : hey_llvm_net_write_all_boxed_value(&connection,&payload);HeyValue ok=hey_json_get_key(hey_value_clone(*out),"ok");need(ok.kind==HEY_BOOL&&ok.as.bool_value,"write succeeds");hey_value_release(ok);hey_llvm_release_value_ptr(out);char data[4]={0};need(read(fds[0],data,4)==3&&!memcmp(data,"a\0b",3),"full network payload bytes");bytes(hey_value_clone(payload),"a\0b",3);hey_value_release(payload);hey_value_release(connection);close(fds[0]);close(fds[1]);
  }
  int fds[2];need(pipe(fds)==0,"read pipe");need(write(fds[1],"a\0b",3)==3,"seed payload");HeyValue connection=hey_json_put(hey_json_empty_object(),hey_string("fd"),hey_int(fds[0]));HeyValue out=hey_net_read_some_builtin(connection,hey_int(3));HeyValue body=hey_json_get_key(out,"value");bytes(hey_json_get_key(body,"data"),"a\0b",3);close(fds[0]);close(fds[1]);
 } else need(0,"known mode");hey_runtime_shutdown();puts("counted-io=PASS");return 0;
}
