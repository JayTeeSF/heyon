#include "../../../runtime/jyt_runtime_bundle.c"
/* Test-only entry points call the actual static production owners. */
int http_probe_write_fd(int fd, JytValue response) {
  return jyt_web_write_response_fd(fd, response, 0, 1000);
}
static JytValue http_probe_response;
static JytValue http_probe_handler(const char *name, JytValue callable, JytValue request, int *ok) {
  (void)name; (void)callable; (void)request;
  *ok = 1;
  return jyt_value_clone(http_probe_response);
}
int http_probe_mux_fd(int fd, JytValue response, long *failed, int *writing) {
  JytWebServeState state = {0};
  state.max_requests = -1; state.armed.max_body = -1;
  state.handler = http_probe_handler;
  JytValue route = jyt_json_empty_object();
  route = jyt_json_put_key(route, "method", jyt_string("GET"));
  route = jyt_json_put_key(route, "path", jyt_string("/"));
  route = jyt_json_put_key(route, "handler", jyt_string("http_probe_handler"));
  state.routes = jyt_json_push(jyt_json_empty_array(), route);
  HeyWebMuxConn connection = {0};
  connection.resp = jyt_nil();
  const char *request = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
  connection.in.buf = jyt_strdup(request);
  connection.in.len = strlen(request); connection.in.cap = connection.in.len + 1;
  http_probe_response = response;
  int result = hey_web_mux_drain(&state, fd, &connection, 1000, 1);
  *failed = atomic_load_explicit(&state.failed, memory_order_relaxed);
  *writing = connection.writing;
  hey_web_mux_conn_free(&connection);
  jyt_value_release(state.routes);
  http_probe_response = jyt_nil();
  return result;
}
