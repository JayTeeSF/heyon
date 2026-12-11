#include "../../../runtime/hey_runtime_bundle.c"

static int calls, middleware_calls;
static HeyValue failing_route;
static int escaped_logging, contained_returned, contained_failed;
static void require(int ok, const char *why) {
  if (!ok) { fprintf(stderr, "FAIL stable borrows: %s\n", why); exit(3); }
}
static HeyValue handler(const char *name, HeyValue callable, HeyValue request, int *ok) {
  (void)callable; *ok=1;
  if (!strcmp(name,"test_middleware")) { middleware_calls++;return hey_value_clone(request); }
  calls++;
  return hey_web_error_response_value(200,"ok");
}
static void views(void) {
  /* This declaration is the stable-owner API's compile-time lifetime control. */
  HeyTextView (*const stable_view)(const HeyValue *) = hey_text_view;
  const char bytes[]="abcdefghijklZ";
  const size_t sizes[]={0,1,12,13};
  for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {
    size_t n=sizes[i];
    HeyValue object=hey_json_empty_object();
    object=hey_json_put_key(object,"field",hey_string_from_range(bytes,n));
    const HeyValue *field=hey_web_borrow_key_ref(object,"field");
    require(field==hey_json_find_value(object.as.json_value,"field"),"field must be actual stored value");
    HeyTextView view=stable_view(field);
    require(!view.owned && view.data==hey_string_value_data(field),"counted view must borrow stable owner");
    require(view.length==n && !memcmp(view.data,bytes,n),"counted literal bytes");
    char scratch[13];int valid;
    const char *cstr=hey_web_borrow_string_key(object,"field",scratch,&valid);
    require(valid && cstr && strlen(cstr)==n && !memcmp(cstr,bytes,n),"C boundary lease bytes");
    HeyValue other=hey_value_clone(object);
    other=hey_json_put_key(other,"field",hey_string("changed"));
    require(view.length==n && !memcmp(view.data,bytes,n),"original owner held through COW mutation");
    require(strlen(cstr)==n && !memcmp(cstr,bytes,n),"C lease held through other collection mutation");
    hey_value_release(other);hey_value_release(object);
  }
  const char nul[]={'a',0,'b'};
  HeyValue value=hey_string_from_range(nul,sizeof(nul));
  HeyTextView view=stable_view(&value);
  require(view.length==sizeof(nul) && !memcmp(view.data,nul,sizeof(nul)),"counted view preserves NUL");
  char scratch[13];char *heap=(char *)1;
  int before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
  const char *refused=hey_string_value_cstr(&value,scratch,sizeof(scratch),&heap);
  hey_runtime_error_silence_pop();int failed=hey_runtime_error_probe_end(before);
  require(!refused && !heap && failed,"actual C boundary refuses counted NUL");
  hey_value_release(value);
  value=hey_int(42);view=stable_view(&value);
  require(view.owned && view.length==2 && !memcmp(view.data,"42",2),"nonString formatting still owned");
  free(view.owned);
}
static HeyValue corrupt_then_fail(const char *name, HeyValue callable, HeyValue request, int *ok) {
  (void)name;(void)callable;(void)request;(void)ok;
  const char bad[]="/old\0changed";
  /* A hostile native callback mutates the borrowed route before failure. The
   * error reporter must still be nonthrowing and preserve the original reason. */
  hey_json_object_set_take(failing_route.as.json_value,"path",hey_string_from_range(bad,sizeof(bad)-1));
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC,"original route failure");
  return hey_nil();
}
static int error_logging(void) {
  failing_route=hey_json_empty_object();
  failing_route=hey_json_put_key(failing_route,"method",hey_string("GET"));
  failing_route=hey_json_put_key(failing_route,"path",hey_string("/old"));
  HeyRuntimeRecovery outer;hey_runtime_recovery_push(&outer);
  if (HEY_RUNTIME_RECOVERY_MARK(&outer)==0) {
    int okay=1;
    HeyValue response=hey_web_call_contained(corrupt_then_fail,"test",hey_nil(),hey_nil(),&okay,failing_route,&contained_failed);
    contained_returned=1;hey_value_release(response);hey_runtime_recovery_pop(&outer,0);
  } else { escaped_logging=1;hey_runtime_recovery_pop(&outer,1); }
  require(!escaped_logging && contained_returned && contained_failed,"error logging must not escape recovered callback");
  require(strstr(hey_runtime_last_error_message(),"original route failure")!=NULL,"logging preserves original failure reason");
  /* The global counter excludes errors caught by a recovery jump. Sample the
   * existing thread-local counter only AFTER the failure boundary has run. */
  int published=hey_runtime_error_probe_begin();hey_runtime_error_probe_end(published);
  require(published==1,"logging must not publish a second failure");
  hey_value_release(failing_route);puts("stable borrow failure logging PASS");return 0;
}
int main(int argc,char **argv) {
  if(argc>1 && !strcmp(argv[1],"error-logging"))return error_logging();
  views();
  HeyValue route=hey_json_empty_object();
  route=hey_json_put_key(route,"method",hey_string("GET"));
  route=hey_json_put_key(route,"path",hey_string("/ok"));
  route=hey_json_put_key(route,"handler",hey_string("test_handler"));
  HeyValue routes=hey_json_empty_array(); routes=hey_json_push(routes,route);
  HeyValue request=hey_json_empty_object();
  request=hey_json_put_key(request,"method",hey_string("GET"));
  request=hey_json_put_key(request,"path",hey_string("/ok"));
  HeyValue response=hey_web_dispatch_with_handler(routes,request,handler);
  require(calls==1,"ordinary route must invoke once"); hey_value_release(response);
  const char bad[]="/ok\0hidden";
  request=hey_json_put_key(request,"path",hey_string_from_range(bad,sizeof(bad)-1));
  int before=hey_runtime_error_probe_begin();
  hey_runtime_error_silence_push();
  response=hey_web_dispatch_with_handler(routes,request,handler);
  hey_runtime_error_silence_pop();
  int failed=hey_runtime_error_probe_end(before);
  require(failed && calls==1,"NUL path must refuse before handler effects");
  hey_value_release(response);
  HeyValue middleware=hey_json_empty_object();
  middleware=hey_json_put_key(middleware,"fn",hey_string("test_middleware"));
  HeyValue middlewares=hey_json_empty_array();middlewares=hey_json_push(middlewares,middleware);
  HeyValue stack=hey_json_empty_object();
  stack=hey_json_put_key(stack,"kind",hey_string("web_stack"));
  stack=hey_json_put_key(stack,"routes",hey_value_clone(routes));
  stack=hey_json_put_key(stack,"middlewares",middlewares);
  before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
  response=hey_web_dispatch_with_handler(stack,request,handler);
  hey_runtime_error_silence_pop();failed=hey_runtime_error_probe_end(before);
  require(failed && middleware_calls==0 && calls==1,"NUL path must refuse before middleware effects");
  hey_value_release(response);hey_value_release(stack);hey_value_release(request);hey_value_release(routes);
  puts("stable borrow boundary PASS");return 0;
}
