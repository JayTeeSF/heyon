#include "../../../runtime/jyt_runtime_bundle.c"
static int ingress_calls;
static JytValue ingress_handler(const char *name, JytValue callable, JytValue request, int *ok) {
 (void)name;(void)callable;*ok=1;ingress_calls++;
 JytValue result=jyt_json_empty_object();
 result=jyt_json_put_key(result,"status",jyt_int(200));
 result=jyt_json_put_key(result,"headers",jyt_json_empty_object());
 JytValue body=jyt_web_borrow_key(request,"body");
 return jyt_json_put_key(result,"body",jyt_value_clone(body));
}
#define CHECK(X,M) do{if(!(X)){fprintf(stderr,"FAIL %s line%d %s\n",name,__LINE__,M);return 21;}}while(0)
static int ingress_equal(JytValue v,const char *p,size_t n){return v.kind==JYT_STRING&&v.as.str.length==n&&(!n||memcmp(v.as.str.data,p,n)==0);}
int http_ingress_probe(const char *name,const char *lane){
 const char *raw="POST /?a=x\0y&b=z HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n\r\nA\0B";
 size_t length=sizeof("POST /?a=x\0y&b=z HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n\r\nA\0B")-1;
 int invalid=0;
 #define RAW(S) do{raw=S;length=sizeof(S)-1;}while(0)
 if(!strcmp(name,"path_nul")){RAW("POST /\0bad HTTP/1.1\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"method_nul")){RAW("PO\0ST / HTTP/1.1\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"header_name_nul")){RAW("POST / HTTP/1.1\r\nX\0evil: yes\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"header_value_nul")){RAW("POST / HTTP/1.1\r\nX: yes\0evil\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"header_ctl")){RAW("POST / HTTP/1.1\r\nX: \x01\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"path_ctl")){RAW("POST /\x01 HTTP/1.1\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"method_ctl")){RAW("PO\x01ST / HTTP/1.1\r\nContent-Length: 3\r\n\r\nA\0B");invalid=1;}
 else if(!strcmp(name,"literal_percent")){RAW("POST /%00?a=%00 HTTP/1.1\r\nContent-Length: 3\r\n\r\nA\0B");}
 else if(!strcmp(name,"require_json")){RAW("POST / HTTP/1.1\r\nContent-Length: 6\r\n\r\n1\0junk");}
 else CHECK(!strcmp(name,"data")||!strcmp(name,"max_body")||!strcmp(name,"accesslog")||!strcmp(name,"defaults"),"known case");
 hey_runtime_set_count_errors(1);int before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
 int defaults=!strcmp(name,"defaults");
 JytValue input=defaults?jyt_int(5):jyt_string_from_range(raw,length);
 JytValue request;
 if(!strcmp(lane,"adapter")||!strcmp(lane,"facade_adapter")){
  JytValue *box=!strcmp(lane,"facade_adapter")?hey_llvm_runtime_core_t1726356036_a1(&input):hey_llvm_runtime_core_t1014060753_a1(&input);request=jyt_value_clone(*box);jyt_value_release(*box);free(box);
  CHECK(defaults?input.kind==JYT_INT&&input.as.int_value==5:ingress_equal(input,raw,length),"borrowed adapter input unchanged");
 }else request=hey_web_request_from_raw(jyt_value_clone(input));
 jyt_value_release(input);
 int errors=hey_runtime_error_probe_end(before);jyt_runtime_error_silence_pop();
 if(!strcmp(lane,"parser")||!strcmp(lane,"adapter")||!strcmp(lane,"facade_adapter")){
  if(invalid){CHECK(request.kind==JYT_NIL&&errors,"metadata refused");}
  else {
   CHECK(!errors&&request.kind==JYT_JSON,"request accepted");
   if(defaults){CHECK(ingress_equal(jyt_web_borrow_key(request,"body"),"",0),"nonString input existing empty body default");CHECK(ingress_equal(jyt_web_borrow_key(request,"method"),"GET",3),"nonString input existing GET default");jyt_value_release(request);return 0;}
   JytValue body=jyt_web_borrow_key(request,"body");
   CHECK(ingress_equal(body,!strcmp(name,"require_json")?"1\0junk":"A\0B",!strcmp(name,"require_json")?6:3),"body full bytes");
   if(!strcmp(name,"data")){
    JytValue query=jyt_web_borrow_key(request,"query");
    CHECK(ingress_equal(jyt_web_borrow_key(query,"a"),"x\0y",3),"query value full bytes");
    CHECK(ingress_equal(jyt_web_borrow_key(query,"b"),"z",1),"query remainder");
    CHECK(ingress_equal(jyt_web_borrow_key(request,"query_string"),"a=x\0y&b=z",9),"query string full bytes");
   }
   if(!strcmp(name,"literal_percent"))CHECK(ingress_equal(jyt_web_borrow_key(request,"path"),"/%00",4),"percent semantics retained");
  }
  jyt_value_release(request);return 0;
 }
 JytValue route=jyt_json_empty_object();route=jyt_json_put_key(route,"method",jyt_string("POST"));route=jyt_json_put_key(route,"path",jyt_string(!strcmp(name,"literal_percent")?"/%00":"/"));route=jyt_json_put_key(route,"handler",jyt_string("ingress_handler"));
 JytValue routes=jyt_json_push(jyt_json_empty_array(),route);ingress_calls=0;
 if(!strcmp(lane,"middleware")){
  HeyWebArmedScans armed={0};armed.max_body=!strcmp(name,"max_body")?2:-1;armed.require_json=!strcmp(name,"require_json");
  JytValue response=hey_web_dispatch_with_handler_armed(routes,request,ingress_handler,&armed);
  JytValue status=jyt_web_borrow_key(response,"status");CHECK(status.kind==JYT_INT&&status.as.int_value==(!strcmp(name,"max_body")?413:400),"middleware status");CHECK(!ingress_calls,"no middleware effect");jyt_value_release(response);
 }else if(!strcmp(lane,"accesslog")){
  JytValue response=jyt_json_empty_object();response=jyt_json_put_key(response,"body",jyt_string_from_range("A\0B",3));
  setenv("JYT_WEB_ACCESS_LOG","1",1);hey_web_access_log_emit(&request,&response,0,NULL);jyt_value_release(response);
 }else{
  int sockets[2];CHECK(socketpair(AF_UNIX,SOCK_STREAM,0,sockets)==0,"socketpair");
  JytWebServeState state={0};state.routes=routes;state.handler=ingress_handler;state.max_requests=1;state.armed.max_body=-1;
  before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  if(!strcmp(lane,"blocking")){
   CHECK(write(sockets[1],raw,length)==(ssize_t)length,"send request");shutdown(sockets[1],SHUT_WR);
   jyt_web_serve_connection(&state,sockets[0]);
  }else{
   HeyWebMuxConn conn={0};conn.resp=jyt_nil();conn.in.buf=(char *)jyt_xmalloc(length+1);memcpy(conn.in.buf,raw,length);conn.in.buf[length]=0;conn.in.len=length;conn.in.cap=length;
   (void)hey_web_mux_drain(&state,sockets[0],&conn,1000,1);hey_web_mux_conn_free(&conn);close(sockets[0]);
  }
  errors=hey_runtime_error_probe_end(before);jyt_runtime_error_silence_pop();
  CHECK(ingress_calls==(invalid?0:1),"exact callback effects");
  if(invalid)CHECK(errors&&atomic_load(&state.failed)==1,"invalid failure propagated");
  else {char wire[1024];ssize_t n=read(sockets[1],wire,sizeof wire);CHECK(n>=3&&!memcmp(wire+n-3,"A\0B",3),"full body over socket");}
  close(sockets[1]);
 }
 jyt_value_release(routes);jyt_value_release(request);return 0;
}
