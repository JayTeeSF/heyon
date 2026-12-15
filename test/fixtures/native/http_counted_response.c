#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
extern int http_probe_write_fd(int, HeyValue);
extern int http_probe_mux_fd(int, HeyValue, long *, int *);
static const void *http_probe_find(const void *haystack,size_t length,const void *needle,size_t width){const unsigned char *h=haystack;if(width>length)return NULL;for(size_t i=0;i<=length-width;i++)if(!memcmp(h+i,needle,width))return h+i;return NULL;}
#define memmem http_probe_find
#define S(s) hey_string_from_range(s,sizeof(s)-1)
#define NEED(x,m) do{if(!(x)){fprintf(stderr,"FAIL %s line=%d %s\n",argv[1],__LINE__,m);return 21;}}while(0)
static HeyValue response(HeyValue body,HeyValue headers){HeyValue r=hey_json_empty_object();r=hey_json_put_key(r,"status",hey_int(201));r=hey_json_put_key(r,"body",body);return hey_json_put_key(r,"headers",headers);}
static int equal(HeyValue v,const char *s,size_t n){return v.kind==HEY_STRING&&v.as.str.length==n&&(!n||!memcmp(v.as.str.data,s,n));}
int main(int argc,char **argv){
 if(argc!=3)return 64;hey_runtime_init();
 HeyValue headers=hey_json_empty_object();const char *name=argv[1];int invalid=0;
 if(!strcmp(name,"name_nul")){headers=hey_json_put(headers,S("content-length\0evil"),S("3"));invalid=1;}
 else if(!strcmp(name,"name_cr")){headers=hey_json_put(headers,S("X\rInjected"),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_lf")){headers=hey_json_put(headers,S("X\nInjected"),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_space")){headers=hey_json_put(headers,S("bad name"),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_colon")){headers=hey_json_put(headers,S("bad:name"),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_empty")){headers=hey_json_put(headers,S(""),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_ctl")){headers=hey_json_put(headers,S("x\x01z"),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_del")){headers=hey_json_put(headers,S("x\x7fz"),S("ok"));invalid=1;}
 else if(!strcmp(name,"name_unicode")){headers=hey_json_put(headers,S("caf\xc3\xa9"),S("ok"));invalid=1;}
 else if(!strcmp(name,"value_nul")){headers=hey_json_put(headers,S("X-Test"),S("ok\0evil"));invalid=1;}
 else if(!strcmp(name,"value_cr")){headers=hey_json_put(headers,S("X-Test"),S("ok\rInjected: yes"));invalid=1;}
 else if(!strcmp(name,"value_lf")){headers=hey_json_put(headers,S("X-Test"),S("ok\nInjected: yes"));invalid=1;}
 else if(!strcmp(name,"value_ctl")){headers=hey_json_put(headers,S("X-Test"),S("ok\x01z"));invalid=1;}
 else if(!strcmp(name,"value_del")){headers=hey_json_put(headers,S("X-Test"),S("ok\x7fz"));invalid=1;}
 else if(!strcmp(name,"late_bad")){headers=hey_json_put(headers,S("X-Good"),S("fine"));headers=hey_json_put(headers,S("X-Bad"),S("bad\0z"));invalid=1;}
 else if(!strcmp(name,"valid_headers")){headers=hey_json_put(headers,S("X!#$%&'*+-.^_`|~"),S("\t caf\xc3\xa9 \t"));headers=hey_json_put(headers,S("X-Number"),hey_int(42));headers=hey_json_put(headers,S("X-Empty"),S(""));}
 else if(!strcmp(name,"custom_length"))headers=hey_json_put(headers,S("CoNtEnT-LeNgTh"),S("3"));
 else if(strcmp(name,"string_body")&&strcmp(name,"bytes_body")&&strcmp(name,"head_string")&&strcmp(name,"head_bytes"))return 64;
 HeyValue body=!strcmp(name,"bytes_body")||!strcmp(name,"head_bytes")?hey_bytes_from_parts((const unsigned char *)"A\0B",3):S("A\0B");
 HeyValue r=response(body,headers);HeyValue original=hey_value_clone(r);
 int head=!strncmp(name,"head_",5);if(head){r=hey_web_head_response(r);HeyValue h=hey_json_get_key(hey_value_clone(r),"headers");HeyValue len=hey_json_get_key(h,"content-length");NEED(equal(len,"3",1),"HEAD full length");hey_value_release(len);}
 int sockets[2];NEED(socketpair(AF_UNIX,SOCK_STREAM,0,sockets)==0,"private socketpair");fcntl(sockets[1],F_SETFL,fcntl(sockets[1],F_GETFL,0)|O_NONBLOCK);
 hey_runtime_set_count_errors(1);int before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
 long failed=0;int writing=0;int rc=!strcmp(argv[2],"mux")?http_probe_mux_fd(sockets[0],r,&failed,&writing):http_probe_write_fd(sockets[0],r);
 int errors=hey_runtime_error_probe_end(before);hey_runtime_error_silence_pop();
 char wire[4096];ssize_t n=recv(sockets[1],wire,sizeof wire,0);
 if(invalid){NEED(errors,"invalid header raises error");NEED(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK),"no HTTP bytes on invalid header");if(!strcmp(argv[2],"mux"))NEED(failed==1&&writing==0,"MUX rejects before write ownership");else NEED(rc==0,"writer propagates failure");}
 else{NEED(!errors,"valid response accepted");NEED(n>0,"wire bytes");const char sep[]="\r\n\r\n";char *end=NULL;for(ssize_t i=0;i+4<=n;i++)if(!memcmp(wire+i,sep,4)){end=wire+i+4;break;}NEED(end,"complete header");NEED(memmem(wire,(size_t)(end-wire),"content-length: 3\r\n",19)||memmem(wire,(size_t)(end-wire),"CoNtEnT-LeNgTh: 3\r\n",19),"counted Content-Length");NEED(n-(end-wire)==(head?0:3),"body length");if(!head)NEED(!memcmp(end,"A\0B",3),"full body bytes");if(!strcmp(name,"valid_headers"))NEED(memmem(wire,(size_t)n,"X-Number: 42\r\n",14),"old nonString conversion");}
 HeyValue saved=hey_json_get_key(hey_value_clone(original),"body");if(saved.kind==HEY_STRING)NEED(equal(saved,"A\0B",3),"original snapshot held");hey_value_release(saved);
 close(sockets[0]);close(sockets[1]);hey_value_release(r);hey_value_release(original);hey_runtime_shutdown();puts("PASS");return 0;
}
