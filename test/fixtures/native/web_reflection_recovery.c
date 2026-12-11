/* Observe the runtime-private mutex so the regression fails instead of hanging indefinitely. */
#include "hey_runtime_bundle.c"

static HeyValue reflection_handler(const char *name, HeyValue callable, HeyValue request, int *ok) {
  (void)name; (void)callable; (void)request; (void)ok;
  hey_value_release(hey_reflection_function_builtin(hey_callable_named("probe_fn", 0)));
  return hey_web_response_value(200, "text/plain", "healthy");
}

static int dispatch_status(void) {
  HeyValue route = hey_json_parse(hey_string("{\"method\":\"GET\",\"path\":\"/reflection\",\"handler\":\"reflection\"}"));
  HeyValue request = hey_json_parse(hey_string("{\"method\":\"GET\",\"path\":\"/reflection\",\"headers\":{},\"body\":\"\"}"));
  int ok = 1, failed = 0;
  HeyValue response = hey_web_call_contained(reflection_handler, "reflection", hey_nil(), request, &ok, route, &failed);
  HeyValue status = hey_json_get_key(hey_value_clone(response), "status");
  int code = status.kind == HEY_INT ? (int)status.as.int_value : -1;
  hey_value_release(status); hey_value_release(response);
  hey_value_release(route); hey_value_release(request);
  return code;
}

int main(void) {
  hey_runtime_init();
  /* A built program registers its metadata from a constructor; register a malformed copy the same way. */
  static const char malformed[] = "{malformed";
  hey_reflection_register(malformed, sizeof(malformed) - 1);
  hey_runtime_error_silence_push();
  int first = dispatch_status();
  if (first != 500) { fprintf(stderr, "first reflection request answered %d, expected 500\n", first); return 1; }
  int locked = pthread_mutex_trylock(&hey_reflection_mutex);
  if (locked != 0) {
    fprintf(stderr, "reflection mutex remained locked after the failed request\n");
    return 1;
  }
  pthread_mutex_unlock(&hey_reflection_mutex);
  if (dispatch_status() != 200) { fputs("following reflection request was not healthy\n", stderr); return 1; }
  hey_runtime_error_silence_pop();
  if (hey_runtime_error_count() != 0) { fputs("request error reached process error count\n", stderr); return 1; }
  hey_runtime_shutdown();
  puts("web_reflection_recovery=PASS first=500 next=200 mutex=released");
  return 0;
}
