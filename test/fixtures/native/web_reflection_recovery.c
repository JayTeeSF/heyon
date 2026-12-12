/* Observe the runtime-private mutex so the regression fails instead of hanging indefinitely. */
#include "jyt_runtime_bundle.c"

static JytValue reflection_handler(const char *name, JytValue callable, JytValue request, int *ok) {
  (void)name; (void)callable; (void)request; (void)ok;
  jyt_value_release(jyt_reflection_function_builtin(jyt_callable_named("probe_fn", 0)));
  return jyt_web_response_value(200, "text/plain", "healthy");
}

static int dispatch_status(void) {
  JytValue route = hey_json_parse(jyt_string("{\"method\":\"GET\",\"path\":\"/reflection\",\"handler\":\"reflection\"}"));
  JytValue request = hey_json_parse(jyt_string("{\"method\":\"GET\",\"path\":\"/reflection\",\"headers\":{},\"body\":\"\"}"));
  int ok = 1, failed = 0;
  JytValue response = jyt_web_call_contained(reflection_handler, "reflection", jyt_nil(), request, &ok, route, &failed);
  JytValue status = jyt_json_get_key(jyt_value_clone(response), "status");
  int code = status.kind == JYT_INT ? (int)status.as.int_value : -1;
  jyt_value_release(status); jyt_value_release(response);
  jyt_value_release(route); jyt_value_release(request);
  return code;
}

int main(void) {
  jyt_runtime_init();
  /* A built program registers its metadata from a constructor; register a malformed copy the same way. */
  static const char malformed[] = "{malformed";
  hey_reflection_register(malformed, sizeof(malformed) - 1);
  jyt_runtime_error_silence_push();
  int first = dispatch_status();
  if (first != 500) { fprintf(stderr, "first reflection request answered %d, expected 500\n", first); return 1; }
  int locked = pthread_mutex_trylock(&hey_reflection_mutex);
  if (locked != 0) {
    fprintf(stderr, "reflection mutex remained locked after the failed request\n");
    return 1;
  }
  pthread_mutex_unlock(&hey_reflection_mutex);
  if (dispatch_status() != 200) { fputs("following reflection request was not healthy\n", stderr); return 1; }
  jyt_runtime_error_silence_pop();
  if (jyt_runtime_error_count() != 0) { fputs("request error reached process error count\n", stderr); return 1; }
  jyt_runtime_shutdown();
  puts("web_reflection_recovery=PASS first=500 next=200 mutex=released");
  return 0;
}
