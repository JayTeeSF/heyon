#include "hey_runtime.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HeyValue *box(HeyValue value) {
  HeyValue *out = malloc(sizeof(*out)); assert(out); *out = value; return out;
}
static HeyValue *shared_result;
static HeyValue *shared_entry(HeyValue **argv, long argc) {
  (void)argv; assert(argc == 1);
  return hey_llvm_box_retain(shared_result);
}
static HeyValue *reply(HeyValue **argv, long argc) {
  assert(argc == 2 && argv[0]->kind == HEY_STRING);
  HeyValue out = hey_json_from_cstr("{\"status\":200,\"headers\":{},\"body\":\"\"}");
  return box(hey_json_put_key(out, "body", hey_value_clone(*argv[0])));
}
static HeyValue *nil_entry(HeyValue **argv, long argc) {
  (void)argv; assert(argc == 1); return hey_llvm_nil_value();
}
static HeyValue *consume_request(HeyValue **argv, long argc) {
  (void)argv; assert(argc == 1);
  return box(hey_json_from_cstr("{\"status\":200,\"headers\":{},\"body\":\"consumed\"}"));
}
static HeyValue *consume_capture(HeyValue **argv, long argc) {
  return reply(argv, argc);
}
static HeyValue routes_for(HeyValue callback) {
  HeyValue route = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
  route = hey_json_put_key(route, "handler", callback);
  return hey_json_array_new_values(1, &route);
}
typedef struct { HeyValue routes; const char *expected; } Work;
static void *run_dispatch(void *arg) {
  Work *work = arg;
  HeyValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
  for (int i = 0; i < 1000; ++i) {
    HeyValue *out = hey_llvm_web_dispatch_value(&work->routes, &request);
    assert(hey_llvm_json_get_key_i64(out, HEY_SDS("status")) == 200);
    HeyValue *body = hey_llvm_json_get_key_value(out, HEY_SDS("body"));
    assert(body->kind == HEY_STRING && !strcmp(body->as.string_value, work->expected));
    hey_llvm_release_value_ptr(body); hey_llvm_release_value_ptr(out);
  }
  HeyValue *path = hey_llvm_json_get_key_value(&request, HEY_SDS("path"));
  assert(path->kind == HEY_STRING && !strcmp(path->as.string_value, "/"));
  hey_llvm_release_value_ptr(path); hey_value_release(request); return NULL;
}
static void invalid_handler(HeyValue callback) {
  HeyValue routes = routes_for(callback);
  HeyValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
  hey_runtime_clear_error();
  hey_runtime_error_silence_push();
  HeyValue *out = hey_llvm_web_dispatch_value(&routes, &request);
  hey_runtime_error_silence_pop();
  assert(hey_runtime_error_count() == 0);
  assert(hey_llvm_json_get_key_i64(out, HEY_SDS("status")) == 500);
  hey_llvm_release_value_ptr(out); hey_value_release(routes); hey_value_release(request);
  hey_runtime_clear_error();
}
static HeyValue require_name(const char *name, HeyValue callable, HeyValue request, int *ok) {
  (void)callable; assert(name != NULL); *ok = 1; return hey_value_clone(request);
}
int main(int argc, char **argv) {
  hey_runtime_init();
  if (argc > 1 && !strcmp(argv[1], "anonymous-middleware")) {
    HeyValue routes = routes_for(hey_callable_direct("route", 1, nil_entry));
    HeyValue middleware = hey_json_put_key(hey_json_empty_object(), "fn", hey_callable_direct("", 1, nil_entry));
    HeyValue list = hey_json_array_new_values(1, &middleware);
    HeyValue stack = hey_json_from_cstr("{\"kind\":\"web_stack\"}");
    stack = hey_json_put_key(stack, "routes", routes); stack = hey_json_put_key(stack, "middlewares", list);
    HeyValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
    HeyValue result = hey_web_dispatch_with_handler(stack, request, require_name);
    hey_value_release(result); hey_value_release(stack); hey_value_release(request);
    hey_runtime_shutdown(); puts("anonymous_middleware=PASS nonnull_diagnostic_name"); return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "serve-borrows")) {
    HeyValue routes = routes_for(hey_callable_direct("route", 1, nil_entry));
    HeyValue options = hey_json_from_cstr("{\"max_requests\":0,\"workers\":1,\"port\":0}");
    HeyValue *result = hey_llvm_web_serve_value(&routes, &options);
    assert(hey_llvm_json_get_key_i64(&options, HEY_SDS("workers")) == 1);
    assert(hey_llvm_json_len_i64(&routes) == 1);
    hey_llvm_release_value_ptr(result); hey_value_release(routes); hey_value_release(options);
    hey_runtime_shutdown(); puts("serve_borrows=PASS caller_inputs_survive"); return 0;
  }
  if (argc > 1 && (!strcmp(argv[1], "invalid-middleware") || !strcmp(argv[1], "nil-middleware"))) {
    HeyValue routes = routes_for(hey_callable_bind(hey_callable_direct("same", 2, reply), hey_string("must-not-run")));
    HeyValue callback = !strcmp(argv[1], "nil-middleware") ? hey_callable_direct("nil", 1, nil_entry) : hey_callable_named("missing", 1);
    HeyValue middleware = hey_json_put_key(hey_json_empty_object(), "fn", callback);
    HeyValue entries[] = {middleware, hey_json_from_cstr("{\"kind\":\"web_middleware\",\"name\":\"log_requests\"}")};
    HeyValue list = hey_json_array_new_values(2, entries);
    HeyValue stack = hey_json_from_cstr("{\"kind\":\"web_stack\"}");
    stack = hey_json_put_key(stack, "routes", routes);
    stack = hey_json_put_key(stack, "middlewares", list);
    HeyValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
    HeyValue *result = hey_llvm_web_dispatch_value(&stack, &request);
    assert(hey_llvm_json_get_key_i64(result, HEY_SDS("status")) == 500);
    assert(hey_runtime_counting_errors() == 0);
    hey_llvm_release_value_ptr(result); hey_value_release(stack); hey_value_release(request);
    hey_runtime_shutdown(); puts("invalid_middleware=PASS process_survives no_handler_fallback"); return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "shared-result")) {
    shared_result = box(hey_json_from_cstr("{\"status\":200,\"headers\":{},\"body\":\"retained\"}"));
    shared_result->box_refs = 0;
    HeyValue routes = routes_for(hey_callable_direct("retained", 1, shared_entry));
    HeyValue request = hey_json_from_cstr("{\"method\":\"GET\",\"path\":\"/\"}");
    HeyValue *result = hey_llvm_web_dispatch_value(&routes, &request);
    assert(hey_llvm_json_get_key_i64(result, HEY_SDS("status")) == 200);
    assert(shared_result->box_refs == 0 && shared_result->kind == HEY_JSON);
    hey_llvm_release_value_ptr(result); hey_value_release(routes); hey_value_release(request);
    hey_llvm_release_value_ptr(shared_result); hey_runtime_shutdown();
    puts("retained_result=PASS independent_owner_survives"); return 0;
  }
  hey_runtime_set_count_errors(1);
  Work a = {routes_for(hey_callable_bind(hey_callable_direct("same", 2, reply), hey_string("left"))), "left"};
  Work b = {routes_for(hey_callable_bind(hey_callable_direct("same", 2, reply), hey_string("right"))), "right"};
  pthread_t x, y;
  assert(!pthread_create(&x, NULL, run_dispatch, &a));
  assert(!pthread_create(&y, NULL, run_dispatch, &b));
  assert(!pthread_join(x, NULL)); assert(!pthread_join(y, NULL));
  Work consumed = {routes_for(hey_callable_direct("consume", 1, consume_request)), "consumed"};
  Work captured = {routes_for(hey_callable_bind(hey_callable_direct("capture", 2, consume_capture), hey_string("captured"))), "captured"};
  run_dispatch(&consumed); run_dispatch(&captured);
  hey_value_release(consumed.routes); hey_value_release(captured.routes);
  invalid_handler(hey_callable_direct("nil", 1, nil_entry));
  invalid_handler(hey_callable_named("same", 1));
  invalid_handler(hey_callable_direct("same", 2, reply));
  invalid_handler(hey_string("same"));
  hey_value_release(a.routes); hey_value_release(b.routes);
  hey_runtime_shutdown(); puts("web_callable_runtime=PASS concurrent=2000 consume_and_capture=2000 named_nil_arity_refused borrowed_inputs_survive");
  return 0;
}
