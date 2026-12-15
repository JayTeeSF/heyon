#include "hey_runtime_bundle.c"
/* Each reviewed String transport family is invoked through the compiled Hey
 * caller (STRING_SOURCE) or its generated core adapter. Borrowed argument
 * credits must be unchanged after an ordinary return and after a recovered
 * failure; the failure must be the core's original first diagnostic. */
static void check(int ok, const char *why) { if (!ok) { fprintf(stderr, "String transport: %s\n", why); exit(91); } }
typedef HeyValue *(*Call)(HeyValue *, HeyValue *, HeyValue *, HeyValue *);
#ifdef STRING_SOURCE
#define CALLEE(name, core) ((Call)(void (*)(void))hey_fn_##name)
#else
#define CALLEE(name, core) ((Call)(void (*)(void))core)
#endif
#ifdef STRING_SOURCE
extern HeyValue *hey_fn_sdk_copy(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_run_command(HeyValue *);
extern HeyValue *hey_fn_executable(HeyValue *);
extern HeyValue *hey_fn_mapped(HeyValue *);
extern HeyValue *hey_fn_installed(HeyValue *);
extern HeyValue *hey_fn_present(HeyValue *);
extern HeyValue *hey_fn_hex_text(HeyValue *);
extern HeyValue *hey_fn_base64_text(HeyValue *);
extern HeyValue *hey_fn_stamp(HeyValue *);
extern HeyValue *hey_fn_connect(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_text_range(HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_bytes_range(HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_remove_package(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_fetch_file(HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_fetch_remote(HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_install_local(HeyValue *, HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_install_verified(HeyValue *, HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *hey_fn_range_once(HeyValue *, HeyValue *, HeyValue *);
#endif
typedef struct { const char *name; int arity; Call call; } Entry;
static size_t refs(HeyValue *v) {
  if (!v) return 0;
  if (v->kind == HEY_STRING) return hey_str_class(&v->as.str) == HEY_STR_OWNED ? hey_sds_refs(hey_string_value_data(v)) : 0;
  if (v->kind == HEY_BYTES) return atomic_load_explicit(&v->as.bytes_value.backing->refs, memory_order_relaxed);
  if (v->kind == HEY_JSON) return v->as.json_value->refs;
  return 0;
}
static HeyValue *invoke(Entry e, HeyValue **a) {
  switch (e.arity) {
    case 1: return ((HeyValue *(*)(HeyValue *))(void (*)(void))e.call)(a[0]);
    case 2: return ((HeyValue *(*)(HeyValue *, HeyValue *))(void (*)(void))e.call)(a[0], a[1]);
    case 3: return ((HeyValue *(*)(HeyValue *, HeyValue *, HeyValue *))(void (*)(void))e.call)(a[0], a[1], a[2]);
    default: return e.call(a[0], a[1], a[2], a[3]);
  }
}
static void snapshot(HeyValue **a, int n, size_t *counts) { for (int i = 0; i < n; i++) counts[i] = refs(a[i]); }
static void same_credits(HeyValue **a, int n, size_t *counts, const char *why) {
  for (int i = 0; i < n; i++) if (refs(a[i]) != counts[i]) { fprintf(stderr, "CREDITS argument %d actual=%zu expected=%zu\n", i, refs(a[i]), counts[i]); check(0, why); }
}
/* An ordinary return: the result has the expected kind, credits are kept. */
static void normal(Entry e, HeyValue **a, HeyKind kind) {
  size_t counts[4]; snapshot(a, e.arity, counts); HeyFrameCleanup *before = hey_thread_errors.frames;
  HeyValue *r = invoke(e, a);
  if (!r || r->kind != kind) fprintf(stderr, "%s returned kind %d, wanted %d\n", e.name, r ? (int)r->kind : -1, (int)kind);
  check(r && r->kind == kind, "result kind");
  hey_llvm_release_value_ptr(r);
  check(hey_thread_errors.frames == before, "normal frame");
  same_credits(a, e.arity, counts, "normal borrowed aliases");
}
/* A recovered failure: original diagnostic, frames and credits restored. */
static void failure(Entry e, HeyValue **a, const char *message) {
  size_t counts[4]; snapshot(a, e.arity, counts); HeyFrameCleanup *before = hey_thread_errors.frames;
  HeyRuntimeRecovery recovery; volatile int returned = 0;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) { HeyValue *r = invoke(e, a); hey_llvm_release_value_ptr(r); returned = 1; }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  if (returned || !strstr(hey_runtime_last_error_message(), message)) fprintf(stderr, "%s: returned=%d message=%s\n", e.name, returned, returned ? "" : hey_runtime_last_error_message());
  check(!returned && hey_thread_errors.count == 1 && strstr(hey_runtime_last_error_message(), message), "original first diagnostic");
  check(hey_thread_errors.frames == before, "recovery frame");
  same_credits(a, e.arity, counts, "consumed argument credit retired");
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
}
static HeyValue object2(const char *k1, HeyValue v1, const char *k2, HeyValue v2) {
  HeyJsonObject *o = hey_json_object_new();
  hey_json_object_set_take(o, k1, v1);
  if (k2) hey_json_object_set_take(o, k2, v2);
  return hey_json_value_take(o);
}
int main(int argc, char **argv) {
  check(argc == 2, "usage: runtime_string_transport WORKDIR");
  hey_runtime_init();
  char path_text[1024];
  snprintf(path_text, sizeof(path_text), "%s/data.txt", argv[1]);
  FILE *file = fopen(path_text, "wb"); check(file != NULL, "fixture file"); fputs("hello", file); fclose(file);
  HeyValue dir = hey_string(argv[1]), path = hey_string(path_text), missing = hey_string("/nonexistent/hey-string-transport");
  HeyValue target = hey_string_from_range(argv[1], strlen(argv[1]));
  HeyValue nul = hey_string_from_range("an owned String backing\0with an embedded NUL", 44), bytes = hey_bytes_from_parts((const unsigned char *)"hi", 2);
  HeyValue zero = hey_int(0), three = hey_int(3), negative = hey_int(-1), wrong = hey_string("not bytes or Int");
  HeyValue manifest = object2("name", hey_string("demo"), "version", hey_string("1.0.0"));
  HeyValue source = object2("path", hey_string("/nonexistent/hey-package-source"), NULL, hey_nil());
  HeyValue checksum = object2("algorithm", hey_string("sha256"), "value", hey_string("00"));
  HeyValue url = hey_string("not a url"), true_command = hey_string("true"), localhost = hey_string("127.0.0.1"), empty_lock = object2("version", hey_int(1), NULL, hey_nil());
  struct { Entry e; HeyValue *ok[4]; HeyKind kind; HeyValue *bad[4]; const char *message; } cases[] = {
    {{"path_copy_sdk_tree", 2, CALLEE(sdk_copy, hey_llvm_runtime_core_t973804222_a2)}, {&missing, &target}, HEY_JSON, {&nul, &target}, "embedded NUL"},
    {{"command", 1, CALLEE(run_command, hey_llvm_runtime_core_t324618930_a1)}, {&true_command}, HEY_JSON, {&nul}, "embedded NUL"},
    {{"path_make_executable", 1, CALLEE(executable, hey_llvm_runtime_core_t1751293058_a1)}, {&path}, HEY_JSON, {&nul}, "embedded NUL"},
    {{"map_readonly", 1, CALLEE(mapped, hey_llvm_runtime_core_t1521090196_a1)}, {&path}, HEY_JSON, {&nul}, "embedded NUL"},
    {{"packages_list_installed", 1, CALLEE(installed, hey_llvm_runtime_core_t149512976_a1)}, {&dir}, HEY_JSON, {&nul}, "embedded NUL"},
    {{"exists?", 1, CALLEE(present, hey_llvm_runtime_core_t245406630_a1)}, {&path}, HEY_BOOL, {&nul}, "embedded NUL"},
    {{"hex", 1, CALLEE(hex_text, hey_llvm_runtime_core_t2125765962_a1)}, {&bytes}, HEY_STRING, {&wrong}, "hex expects bytes"},
    {{"base64", 1, CALLEE(base64_text, hey_llvm_runtime_core_t1884188346_a1)}, {&bytes}, HEY_STRING, {&wrong}, "base64 expects bytes"},
    {{"utc_iso8601_at", 1, CALLEE(stamp, hey_llvm_runtime_core_t1226463398_a1)}, {&zero}, HEY_STRING, {&wrong}, "utc_iso8601_at expects"},
    {{"net_connect_host", 2, CALLEE(connect, hey_llvm_runtime_core_t1357481820_a2)}, {&localhost, &zero}, HEY_JSON, {&nul, &three}, "embedded NUL"},
    {{"read_range", 3, CALLEE(text_range, hey_llvm_runtime_core_t1453076795_a3)}, {&path, &zero, &three}, HEY_STRING, {&path, &negative, &three}, "read_range expects"},
    {{"read_bytes_at", 3, CALLEE(bytes_range, hey_llvm_runtime_core_t1495788635_a3)}, {&path, &zero, &three}, HEY_BYTES, {&path, &negative, &three}, "read_bytes_at expects"},
    {{"packages_remove", 2, CALLEE(remove_package, hey_llvm_runtime_core_t202814717_a2)}, {&dir, &manifest}, HEY_JSON, {&nul, &manifest}, "embedded NUL"},
    {{"packages_fetch_file", 3, CALLEE(fetch_file, hey_llvm_runtime_core_t2111037826_a3)}, {&missing, &target, &checksum}, HEY_JSON, {&nul, &target, &checksum}, "embedded NUL"},
    {{"packages_fetch_remote", 3, CALLEE(fetch_remote, hey_llvm_runtime_core_t565244690_a3)}, {&url, &target, &checksum}, HEY_JSON, {&nul, &target, &checksum}, "embedded NUL"},
    {{"packages_install_local", 4, CALLEE(install_local, hey_llvm_runtime_core_t305647152_a4)}, {&dir, &manifest, &source, &empty_lock}, HEY_JSON, {&nul, &manifest, &source, &empty_lock}, "embedded NUL"},
    {{"packages_install_verified_local", 4, CALLEE(install_verified, hey_llvm_runtime_core_t1614161405_a4)}, {&dir, &manifest, &source, &empty_lock}, HEY_JSON, {&nul, &manifest, &source, &empty_lock}, "embedded NUL"},
  };
  for (int round = 0; round < 20; round++) {
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      normal(cases[i].e, cases[i].ok, cases[i].kind);
      failure(cases[i].e, cases[i].bad, cases[i].message);
    }
  }
#ifdef STRING_SOURCE
  HeyValue *once = hey_fn_range_once(&path, &zero, &three);
  check(once && once->kind == HEY_BYTES && once->as.bytes_value.length == 3, "source once result");
  hey_llvm_release_value_ptr(once);
#endif
  HeyValue *kept = hey_llvm_runtime_core_t1495788635_a3(&path, &zero, &three);
  hey_value_release(path);
  check(kept && kept->kind == HEY_BYTES && kept->as.bytes_value.length == 3, "owned result after inputs retire");
  hey_llvm_release_value_ptr(kept);
  HeyValue rest[] = {dir, missing, target, nul, bytes, wrong, manifest, source, checksum, url, true_command, localhost, empty_lock};
  for (size_t i = 0; i < sizeof(rest) / sizeof(rest[0]); i++) hey_value_release(rest[i]);
  hey_runtime_shutdown();
  puts("String transport PASS");
  return 0;
}
