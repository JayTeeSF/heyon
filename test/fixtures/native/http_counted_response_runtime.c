#include "../../../runtime/hey_runtime_bundle.c"
/* Test-only entry points call the actual static production owners. */
int http_probe_write_fd(int fd, HeyValue response) {
  return hey_web_write_response_fd(fd, response, 0, 1000);
}
static HeyValue http_probe_response;
static HeyValue http_probe_handler(const char *name, HeyValue callable, HeyValue request, int *ok) {
  (void)name; (void)callable; (void)request;
  *ok = 1;
  return hey_value_clone(http_probe_response);
}
int http_probe_mux_fd(int fd, HeyValue response, long *failed, int *writing) {
  HeyWebServeState state = {0};
  state.max_requests = -1; state.armed.max_body = -1;
  state.handler = http_probe_handler;
  HeyValue route = hey_json_empty_object();
  route = hey_json_put_key(route, "method", hey_string("GET"));
  route = hey_json_put_key(route, "path", hey_string("/"));
  route = hey_json_put_key(route, "handler", hey_string("http_probe_handler"));
  state.routes = hey_json_push(hey_json_empty_array(), route);
  HeyWebMuxConn connection = {0};
  connection.resp = hey_nil();
  const char *request = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
  connection.in.buf = hey_strdup(request);
  connection.in.len = strlen(request); connection.in.cap = connection.in.len + 1;
  http_probe_response = response;
  int result = hey_web_mux_drain(&state, fd, &connection, 1000, 1);
  *failed = atomic_load_explicit(&state.failed, memory_order_relaxed);
  *writing = connection.writing;
  hey_web_mux_conn_free(&connection);
  hey_value_release(state.routes);
  http_probe_response = hey_nil();
  return result;
}
