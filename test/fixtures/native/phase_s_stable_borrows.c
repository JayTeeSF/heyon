#include "../../../runtime/jyt_runtime_bundle.c"

static int calls, middleware_calls;
static JytValue failing_route;
static int escaped_logging, contained_returned, contained_failed;
static void require(int ok, const char *why) {
  if (!ok) { fprintf(stderr, "FAIL stable borrows: %s\n", why); exit(3); }
}
static JytValue handler(const char *name, JytValue callable, JytValue request, int *ok) {
  (void)callable; *ok=1;
  if (!strcmp(name,"test_middleware")) { middleware_calls++;return jyt_value_clone(request); }
  calls++;
  return jyt_web_error_response_value(200,"ok");
}
static void views(void) {
  /* This declaration is the stable-owner API's compile-time lifetime control. */
  JytTextView (*const stable_view)(const JytValue *) = jyt_text_view;
  const char bytes[]="abcdefghijklZ";
  const size_t sizes[]={0,1,12,13};
  for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {
    size_t n=sizes[i];
    JytValue object=jyt_json_empty_object();
    object=jyt_json_put_key(object,"field",jyt_string_from_range(bytes,n));
    const JytValue *field=jyt_web_borrow_key_ref(object,"field");
    require(field==jyt_json_find_value(object.as.json_value,"field"),"field must be actual stored value");
    JytTextView view=stable_view(field);
    require(!view.owned && view.data==jyt_string_value_data(field),"counted view must borrow stable owner");
    require(view.length==n && !memcmp(view.data,bytes,n),"counted literal bytes");
    char scratch[13];int valid;
    const char *cstr=jyt_web_borrow_string_key(object,"field",scratch,&valid);
    require(valid && cstr && strlen(cstr)==n && !memcmp(cstr,bytes,n),"C boundary lease bytes");
    JytValue other=jyt_value_clone(object);
    other=jyt_json_put_key(other,"field",jyt_string("changed"));
    require(view.length==n && !memcmp(view.data,bytes,n),"original owner held through COW mutation");
    require(strlen(cstr)==n && !memcmp(cstr,bytes,n),"C lease held through other collection mutation");
    jyt_value_release(other);jyt_value_release(object);
  }
  const char nul[]={'a',0,'b'};
  JytValue value=jyt_string_from_range(nul,sizeof(nul));
  JytTextView view=stable_view(&value);
  require(view.length==sizeof(nul) && !memcmp(view.data,nul,sizeof(nul)),"counted view preserves NUL");
  char scratch[13];char *heap=(char *)1;
  int before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  const char *refused=jyt_string_value_cstr(&value,scratch,sizeof(scratch),&heap);
  jyt_runtime_error_silence_pop();int failed=hey_runtime_error_probe_end(before);
  require(!refused && !heap && failed,"actual C boundary refuses counted NUL");
  jyt_value_release(value);
  value=jyt_int(42);view=stable_view(&value);
  require(view.owned && view.length==2 && !memcmp(view.data,"42",2),"nonString formatting still owned");
  free(view.owned);
}
static JytValue corrupt_then_fail(const char *name, JytValue callable, JytValue request, int *ok) {
  (void)name;(void)callable;(void)request;(void)ok;
  const char bad[]="/old\0changed";
  /* A hostile native callback mutates the borrowed route before failure. The
   * error reporter must still be nonthrowing and preserve the original reason. */
  jyt_json_object_set_take(failing_route.as.json_value,"path",jyt_string_from_range(bad,sizeof(bad)-1));
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,"original route failure");
  return jyt_nil();
}
static int error_logging(void) {
  failing_route=jyt_json_empty_object();
  failing_route=jyt_json_put_key(failing_route,"method",jyt_string("GET"));
  failing_route=jyt_json_put_key(failing_route,"path",jyt_string("/old"));
  JytRuntimeRecovery outer;jyt_runtime_recovery_push(&outer);
  if (JYT_RUNTIME_RECOVERY_MARK(&outer)==0) {
    int okay=1;
    JytValue response=jyt_web_call_contained(corrupt_then_fail,"test",jyt_nil(),jyt_nil(),&okay,failing_route,&contained_failed);
    contained_returned=1;jyt_value_release(response);jyt_runtime_recovery_pop(&outer,0);
  } else { escaped_logging=1;jyt_runtime_recovery_pop(&outer,1); }
  require(!escaped_logging && contained_returned && contained_failed,"error logging must not escape recovered callback");
  require(strstr(jyt_runtime_last_error_message(),"original route failure")!=NULL,"logging preserves original failure reason");
  /* The global counter excludes errors caught by a recovery jump. Sample the
   * existing thread-local counter only AFTER the failure boundary has run. */
  int published=hey_runtime_error_probe_begin();hey_runtime_error_probe_end(published);
  require(published==1,"logging must not publish a second failure");
  jyt_value_release(failing_route);puts("stable borrow failure logging PASS");return 0;
}
int main(int argc,char **argv) {
  if(argc>1 && !strcmp(argv[1],"error-logging"))return error_logging();
  views();
  JytValue route=jyt_json_empty_object();
  route=jyt_json_put_key(route,"method",jyt_string("GET"));
  route=jyt_json_put_key(route,"path",jyt_string("/ok"));
  route=jyt_json_put_key(route,"handler",jyt_string("test_handler"));
  JytValue routes=jyt_json_empty_array(); routes=jyt_json_push(routes,route);
  JytValue request=jyt_json_empty_object();
  request=jyt_json_put_key(request,"method",jyt_string("GET"));
  request=jyt_json_put_key(request,"path",jyt_string("/ok"));
  JytValue response=hey_web_dispatch_with_handler(routes,request,handler);
  require(calls==1,"ordinary route must invoke once"); jyt_value_release(response);
  const char bad[]="/ok\0hidden";
  request=jyt_json_put_key(request,"path",jyt_string_from_range(bad,sizeof(bad)-1));
  int before=hey_runtime_error_probe_begin();
  jyt_runtime_error_silence_push();
  response=hey_web_dispatch_with_handler(routes,request,handler);
  jyt_runtime_error_silence_pop();
  int failed=hey_runtime_error_probe_end(before);
  require(failed && calls==1,"NUL path must refuse before handler effects");
  jyt_value_release(response);
  JytValue middleware=jyt_json_empty_object();
  middleware=jyt_json_put_key(middleware,"fn",jyt_string("test_middleware"));
  JytValue middlewares=jyt_json_empty_array();middlewares=jyt_json_push(middlewares,middleware);
  JytValue stack=jyt_json_empty_object();
  stack=jyt_json_put_key(stack,"kind",jyt_string("web_stack"));
  stack=jyt_json_put_key(stack,"routes",jyt_value_clone(routes));
  stack=jyt_json_put_key(stack,"middlewares",middlewares);
  before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  response=hey_web_dispatch_with_handler(stack,request,handler);
  jyt_runtime_error_silence_pop();failed=hey_runtime_error_probe_end(before);
  require(failed && middleware_calls==0 && calls==1,"NUL path must refuse before middleware effects");
  jyt_value_release(response);jyt_value_release(stack);jyt_value_release(request);jyt_value_release(routes);
  puts("stable borrow boundary PASS");return 0;
}
