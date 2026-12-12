#include "jyt_runtime.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JytValue *box(JytValue value) {
  JytValue *out = malloc(sizeof(*out)); assert(out); *out = value; return out;
}
static JytValue *shared_result;
static JytValue *shared_entry(JytValue **argv, long argc) {
  (void)argv; assert(argc == 1);
  return jyt_llvm_box_retain(shared_result);
}
static JytValue *reply(JytValue **argv, long argc) {
  assert(argc == 2 && argv[0]->kind == JYT_STRING);
  JytValue out = hey_json_from_cstr("{\"status\":200,\"headers\":{},\"body\":\"\"}");
  return box(jyt_json_put_key(out, "body", jyt_value_clone(*argv[0])));
}
static JytValue *nil_entry(JytValue **argv, long argc) {
  (void)argv; assert(argc == 1); return jyt_llvm_nil_value();
}
static JytValue *consume_request(JytValue **argv, long argc) {
  (void)argv; assert(argc == 1);
  return box(hey_json_from_cstr("{\"status\":200,\"headers\":{},\"body\":\"consumed\"}"));
}
static JytValue *consume_capture(JytValue **argv, long argc) {
  return reply(argv, argc);
}
static JytValue routes_for(JytValue callback) {
  JytValue route = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
  route = jyt_json_put_key(route, "handler", callback);
  return jyt_json_array_new_values(1, &route);
}
typedef struct { JytValue routes; const char *expected; } Work;
static void *run_dispatch(void *arg) {
  Work *work = arg;
  JytValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
  for (int i = 0; i < 1000; ++i) {
    JytValue *out = hey_llvm_web_dispatch_value(&work->routes, &request);
    assert(jyt_llvm_json_get_key_i64(out, JYT_SDS("status")) == 200);
    JytValue *body = jyt_llvm_json_get_key_value(out, JYT_SDS("body"));
    assert(body->kind == JYT_STRING && !strcmp(body->as.string_value, work->expected));
    jyt_llvm_release_value_ptr(body); jyt_llvm_release_value_ptr(out);
  }
  JytValue *path = jyt_llvm_json_get_key_value(&request, JYT_SDS("path"));
  assert(path->kind == JYT_STRING && !strcmp(path->as.string_value, "/"));
  jyt_llvm_release_value_ptr(path); jyt_value_release(request); return NULL;
}
static void invalid_handler(JytValue callback) {
  JytValue routes = routes_for(callback);
  JytValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
  jyt_runtime_clear_error();
  jyt_runtime_error_silence_push();
  JytValue *out = hey_llvm_web_dispatch_value(&routes, &request);
  jyt_runtime_error_silence_pop();
  assert(jyt_runtime_error_count() == 0);
  assert(jyt_llvm_json_get_key_i64(out, JYT_SDS("status")) == 500);
  jyt_llvm_release_value_ptr(out); jyt_value_release(routes); jyt_value_release(request);
  jyt_runtime_clear_error();
}
static JytValue require_name(const char *name, JytValue callable, JytValue request, int *ok) {
  (void)callable; assert(name != NULL); *ok = 1; return jyt_value_clone(request);
}
int main(int argc, char **argv) {
  jyt_runtime_init();
  if (argc > 1 && !strcmp(argv[1], "anonymous-middleware")) {
    JytValue routes = routes_for(jyt_callable_direct("route", 1, nil_entry));
    JytValue middleware = jyt_json_put_key(jyt_json_empty_object(), "fn", jyt_callable_direct("", 1, nil_entry));
    JytValue list = jyt_json_array_new_values(1, &middleware);
    JytValue stack = hey_json_from_cstr("{\"kind\":\"web_stack\"}");
    stack = jyt_json_put_key(stack, "routes", routes); stack = jyt_json_put_key(stack, "middlewares", list);
    JytValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
    JytValue result = hey_web_dispatch_with_handler(stack, request, require_name);
    jyt_value_release(result); jyt_value_release(stack); jyt_value_release(request);
    jyt_runtime_shutdown(); puts("anonymous_middleware=PASS nonnull_diagnostic_name"); return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "serve-borrows")) {
    JytValue routes = routes_for(jyt_callable_direct("route", 1, nil_entry));
    JytValue options = hey_json_from_cstr("{\"max_requests\":0,\"workers\":1,\"port\":0}");
    JytValue *result = hey_llvm_web_serve_value(&routes, &options);
    assert(jyt_llvm_json_get_key_i64(&options, JYT_SDS("workers")) == 1);
    assert(jyt_llvm_json_len_i64(&routes) == 1);
    jyt_llvm_release_value_ptr(result); jyt_value_release(routes); jyt_value_release(options);
    jyt_runtime_shutdown(); puts("serve_borrows=PASS caller_inputs_survive"); return 0;
  }
  if (argc > 1 && (!strcmp(argv[1], "invalid-middleware") || !strcmp(argv[1], "nil-middleware"))) {
    JytValue routes = routes_for(jyt_callable_bind(jyt_callable_direct("same", 2, reply), jyt_string("must-not-run")));
    JytValue callback = !strcmp(argv[1], "nil-middleware") ? jyt_callable_direct("nil", 1, nil_entry) : jyt_callable_named("missing", 1);
    JytValue middleware = jyt_json_put_key(jyt_json_empty_object(), "fn", callback);
    JytValue entries[] = {middleware, hey_json_from_cstr("{\"kind\":\"web_middleware\",\"name\":\"log_requests\"}")};
    JytValue list = jyt_json_array_new_values(2, entries);
    JytValue stack = hey_json_from_cstr("{\"kind\":\"web_stack\"}");
    stack = jyt_json_put_key(stack, "routes", routes);
    stack = jyt_json_put_key(stack, "middlewares", list);
    JytValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
    JytValue *result = hey_llvm_web_dispatch_value(&stack, &request);
    assert(jyt_llvm_json_get_key_i64(result, JYT_SDS("status")) == 500);
    assert(hey_runtime_counting_errors() == 0);
    jyt_llvm_release_value_ptr(result); jyt_value_release(stack); jyt_value_release(request);
    jyt_runtime_shutdown(); puts("invalid_middleware=PASS process_survives no_handler_fallback"); return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "shared-result")) {
    shared_result = box(hey_json_from_cstr("{\"status\":200,\"headers\":{},\"body\":\"retained\"}"));
    shared_result->box_refs = 0;
    JytValue routes = routes_for(jyt_callable_direct("retained", 1, shared_entry));
    JytValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
    JytValue *result = hey_llvm_web_dispatch_value(&routes, &request);
    assert(jyt_llvm_json_get_key_i64(result, JYT_SDS("status")) == 200);
    assert(shared_result->box_refs == 0 && shared_result->kind == JYT_JSON);
    jyt_llvm_release_value_ptr(result); jyt_value_release(routes); jyt_value_release(request);
    jyt_llvm_release_value_ptr(shared_result); jyt_runtime_shutdown();
    puts("retained_result=PASS independent_owner_survives"); return 0;
  }
  hey_runtime_set_count_errors(1);
  Work a = {routes_for(jyt_callable_bind(jyt_callable_direct("same", 2, reply), jyt_string("left"))), "left"};
  Work b = {routes_for(jyt_callable_bind(jyt_callable_direct("same", 2, reply), jyt_string("right"))), "right"};
  pthread_t x, y;
  assert(!pthread_create(&x, NULL, run_dispatch, &a));
  assert(!pthread_create(&y, NULL, run_dispatch, &b));
  assert(!pthread_join(x, NULL)); assert(!pthread_join(y, NULL));
  Work consumed = {routes_for(jyt_callable_direct("consume", 1, consume_request)), "consumed"};
  Work captured = {routes_for(jyt_callable_bind(jyt_callable_direct("capture", 2, consume_capture), jyt_string("captured"))), "captured"};
  run_dispatch(&consumed); run_dispatch(&captured);
  jyt_value_release(consumed.routes); jyt_value_release(captured.routes);
  invalid_handler(jyt_callable_direct("nil", 1, nil_entry));
  invalid_handler(jyt_callable_named("same", 1));
  invalid_handler(jyt_callable_direct("same", 2, reply));
  invalid_handler(jyt_string("same"));
  jyt_value_release(a.routes); jyt_value_release(b.routes);
  jyt_runtime_shutdown(); puts("web_callable_runtime=PASS concurrent=2000 consume_and_capture=2000 named_nil_arity_refused borrowed_inputs_survive");
  return 0;
}
