#include "jyt_runtime_bundle.c"
/* Each reviewed String transport family is invoked through the compiled Hey
 * caller (STRING_SOURCE) or its generated core adapter. Borrowed argument
 * credits must be unchanged after an ordinary return and after a recovered
 * failure; the failure must be the core's original first diagnostic. */
static void check(int ok, const char *why) { if (!ok) { fprintf(stderr, "String transport: %s\n", why); exit(91); } }
typedef JytValue *(*Call)(JytValue *, JytValue *, JytValue *, JytValue *);
#ifdef STRING_SOURCE
#define CALLEE(name, core) ((Call)(void (*)(void))jyt_fn_##name)
#else
#define CALLEE(name, core) ((Call)(void (*)(void))core)
#endif
#ifdef STRING_SOURCE
extern JytValue *hey_fn_sdk_copy(JytValue *, JytValue *);
extern JytValue *hey_fn_run_command(JytValue *);
extern JytValue *hey_fn_executable(JytValue *);
extern JytValue *hey_fn_mapped(JytValue *);
extern JytValue *hey_fn_installed(JytValue *);
extern JytValue *hey_fn_present(JytValue *);
extern JytValue *hey_fn_hex_text(JytValue *);
extern JytValue *hey_fn_base64_text(JytValue *);
extern JytValue *hey_fn_stamp(JytValue *);
extern JytValue *hey_fn_connect(JytValue *, JytValue *);
extern JytValue *hey_fn_text_range(JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_bytes_range(JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_remove_package(JytValue *, JytValue *);
extern JytValue *hey_fn_fetch_file(JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_fetch_remote(JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_install_local(JytValue *, JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_install_verified(JytValue *, JytValue *, JytValue *, JytValue *);
extern JytValue *hey_fn_range_once(JytValue *, JytValue *, JytValue *);
#endif
typedef struct { const char *name; int arity; Call call; } Entry;
static size_t refs(JytValue *v) {
  if (!v) return 0;
  if (v->kind == JYT_STRING) return jyt_str_class(&v->as.str) == JYT_STR_OWNED ? jyt_sds_refs(jyt_string_value_data(v)) : 0;
  if (v->kind == JYT_BYTES) return atomic_load_explicit(&v->as.bytes_value.backing->refs, memory_order_relaxed);
  if (v->kind == JYT_JSON) return v->as.json_value->refs;
  return 0;
}
static JytValue *invoke(Entry e, JytValue **a) {
  switch (e.arity) {
    case 1: return ((JytValue *(*)(JytValue *))(void (*)(void))e.call)(a[0]);
    case 2: return ((JytValue *(*)(JytValue *, JytValue *))(void (*)(void))e.call)(a[0], a[1]);
    case 3: return ((JytValue *(*)(JytValue *, JytValue *, JytValue *))(void (*)(void))e.call)(a[0], a[1], a[2]);
    default: return e.call(a[0], a[1], a[2], a[3]);
  }
}
static void snapshot(JytValue **a, int n, size_t *counts) { for (int i = 0; i < n; i++) counts[i] = refs(a[i]); }
static void same_credits(JytValue **a, int n, size_t *counts, const char *why) {
  for (int i = 0; i < n; i++) if (refs(a[i]) != counts[i]) { fprintf(stderr, "CREDITS argument %d actual=%zu expected=%zu\n", i, refs(a[i]), counts[i]); check(0, why); }
}
/* An ordinary return: the result has the expected kind, credits are kept. */
static void normal(Entry e, JytValue **a, JytKind kind) {
  size_t counts[4]; snapshot(a, e.arity, counts); JytFrameCleanup *before = jyt_thread_errors.frames;
  JytValue *r = invoke(e, a);
  if (!r || r->kind != kind) fprintf(stderr, "%s returned kind %d, wanted %d\n", e.name, r ? (int)r->kind : -1, (int)kind);
  check(r && r->kind == kind, "result kind");
  jyt_llvm_release_value_ptr(r);
  check(jyt_thread_errors.frames == before, "normal frame");
  same_credits(a, e.arity, counts, "normal borrowed aliases");
}
/* A recovered failure: original diagnostic, frames and credits restored. */
static void failure(Entry e, JytValue **a, const char *message) {
  size_t counts[4]; snapshot(a, e.arity, counts); JytFrameCleanup *before = jyt_thread_errors.frames;
  JytRuntimeRecovery recovery; volatile int returned = 0;
  jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) { JytValue *r = invoke(e, a); jyt_llvm_release_value_ptr(r); returned = 1; }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  if (returned || !strstr(jyt_runtime_last_error_message(), message)) fprintf(stderr, "%s: returned=%d message=%s\n", e.name, returned, returned ? "" : jyt_runtime_last_error_message());
  check(!returned && jyt_thread_errors.count == 1 && strstr(jyt_runtime_last_error_message(), message), "original first diagnostic");
  check(jyt_thread_errors.frames == before, "recovery frame");
  same_credits(a, e.arity, counts, "consumed argument credit retired");
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
}
static JytValue object2(const char *k1, JytValue v1, const char *k2, JytValue v2) {
  JytJsonObject *o = jyt_json_object_new();
  jyt_json_object_set_take(o, k1, v1);
  if (k2) jyt_json_object_set_take(o, k2, v2);
  return jyt_json_value_take(o);
}
int main(int argc, char **argv) {
  check(argc == 2, "usage: runtime_string_transport WORKDIR");
  jyt_runtime_init();
  char path_text[1024];
  snprintf(path_text, sizeof(path_text), "%s/data.txt", argv[1]);
  FILE *file = fopen(path_text, "wb"); check(file != NULL, "fixture file"); fputs("hello", file); fclose(file);
  JytValue dir = jyt_string(argv[1]), path = jyt_string(path_text), missing = jyt_string("/nonexistent/hey-string-transport");
  JytValue target = jyt_string_from_range(argv[1], strlen(argv[1]));
  JytValue nul = jyt_string_from_range("an owned String backing\0with an embedded NUL", 44), bytes = jyt_bytes_from_parts((const unsigned char *)"hi", 2);
  JytValue zero = jyt_int(0), three = jyt_int(3), negative = jyt_int(-1), wrong = jyt_string("not bytes or Int");
  JytValue manifest = object2("name", jyt_string("demo"), "version", jyt_string("1.0.0"));
  JytValue source = object2("path", jyt_string("/nonexistent/hey-package-source"), NULL, jyt_nil());
  JytValue checksum = object2("algorithm", jyt_string("sha256"), "value", jyt_string("00"));
  JytValue url = jyt_string("not a url"), true_command = jyt_string("true"), localhost = jyt_string("127.0.0.1"), empty_lock = object2("version", jyt_int(1), NULL, jyt_nil());
  struct { Entry e; JytValue *ok[4]; JytKind kind; JytValue *bad[4]; const char *message; } cases[] = {
    {{"path_copy_sdk_tree", 2, CALLEE(sdk_copy, hey_llvm_runtime_core_t973804222_a2)}, {&missing, &target}, JYT_JSON, {&nul, &target}, "embedded NUL"},
    {{"command", 1, CALLEE(run_command, hey_llvm_runtime_core_t324618930_a1)}, {&true_command}, JYT_JSON, {&nul}, "embedded NUL"},
    {{"path_make_executable", 1, CALLEE(executable, hey_llvm_runtime_core_t1751293058_a1)}, {&path}, JYT_JSON, {&nul}, "embedded NUL"},
    {{"map_readonly", 1, CALLEE(mapped, hey_llvm_runtime_core_t1521090196_a1)}, {&path}, JYT_JSON, {&nul}, "embedded NUL"},
    {{"packages_list_installed", 1, CALLEE(installed, hey_llvm_runtime_core_t149512976_a1)}, {&dir}, JYT_JSON, {&nul}, "embedded NUL"},
    {{"exists?", 1, CALLEE(present, hey_llvm_runtime_core_t245406630_a1)}, {&path}, JYT_BOOL, {&nul}, "embedded NUL"},
    {{"hex", 1, CALLEE(hex_text, hey_llvm_runtime_core_t2125765962_a1)}, {&bytes}, JYT_STRING, {&wrong}, "hex expects bytes"},
    {{"base64", 1, CALLEE(base64_text, hey_llvm_runtime_core_t1884188346_a1)}, {&bytes}, JYT_STRING, {&wrong}, "base64 expects bytes"},
    {{"utc_iso8601_at", 1, CALLEE(stamp, hey_llvm_runtime_core_t1226463398_a1)}, {&zero}, JYT_STRING, {&wrong}, "utc_iso8601_at expects"},
    {{"net_connect_host", 2, CALLEE(connect, hey_llvm_runtime_core_t1357481820_a2)}, {&localhost, &zero}, JYT_JSON, {&nul, &three}, "embedded NUL"},
    {{"read_range", 3, CALLEE(text_range, hey_llvm_runtime_core_t1453076795_a3)}, {&path, &zero, &three}, JYT_STRING, {&path, &negative, &three}, "read_range expects"},
    {{"read_bytes_at", 3, CALLEE(bytes_range, hey_llvm_runtime_core_t1495788635_a3)}, {&path, &zero, &three}, JYT_BYTES, {&path, &negative, &three}, "read_bytes_at expects"},
    {{"packages_remove", 2, CALLEE(remove_package, hey_llvm_runtime_core_t202814717_a2)}, {&dir, &manifest}, JYT_JSON, {&nul, &manifest}, "embedded NUL"},
    {{"packages_fetch_file", 3, CALLEE(fetch_file, hey_llvm_runtime_core_t2111037826_a3)}, {&missing, &target, &checksum}, JYT_JSON, {&nul, &target, &checksum}, "embedded NUL"},
    {{"packages_fetch_remote", 3, CALLEE(fetch_remote, hey_llvm_runtime_core_t565244690_a3)}, {&url, &target, &checksum}, JYT_JSON, {&nul, &target, &checksum}, "embedded NUL"},
    {{"packages_install_local", 4, CALLEE(install_local, hey_llvm_runtime_core_t305647152_a4)}, {&dir, &manifest, &source, &empty_lock}, JYT_JSON, {&nul, &manifest, &source, &empty_lock}, "embedded NUL"},
    {{"packages_install_verified_local", 4, CALLEE(install_verified, hey_llvm_runtime_core_t1614161405_a4)}, {&dir, &manifest, &source, &empty_lock}, JYT_JSON, {&nul, &manifest, &source, &empty_lock}, "embedded NUL"},
  };
  for (int round = 0; round < 20; round++) {
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      normal(cases[i].e, cases[i].ok, cases[i].kind);
      failure(cases[i].e, cases[i].bad, cases[i].message);
    }
  }
#ifdef STRING_SOURCE
  JytValue *once = hey_fn_range_once(&path, &zero, &three);
  check(once && once->kind == JYT_BYTES && once->as.bytes_value.length == 3, "source once result");
  jyt_llvm_release_value_ptr(once);
#endif
  JytValue *kept = hey_llvm_runtime_core_t1495788635_a3(&path, &zero, &three);
  jyt_value_release(path);
  check(kept && kept->kind == JYT_BYTES && kept->as.bytes_value.length == 3, "owned result after inputs retire");
  jyt_llvm_release_value_ptr(kept);
  JytValue rest[] = {dir, missing, target, nul, bytes, wrong, manifest, source, checksum, url, true_command, localhost, empty_lock};
  for (size_t i = 0; i < sizeof(rest) / sizeof(rest[0]); i++) jyt_value_release(rest[i]);
  jyt_runtime_shutdown();
  puts("String transport PASS");
  return 0;
}
