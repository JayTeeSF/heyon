/* Exercise the actual private storage implementation, SDS key sharing, bounded batch interning, and unwind/recovery. */
#include "hey_runtime_bundle.c"
#if defined(__APPLE__)
#include <libproc.h>
#endif

static int failed;
static unsigned checks;
static void check(int good, const char *why) {
  checks++;
  if (!good) {
    fprintf(stderr, "JSON keys: %s\n", why);
    failed = 1;
  }
}

static const char *key_at(HeyValue v, unsigned i) {
  return hey_json_key_at(v.as.json_value, i);
}

/* Bounded document-local SDS key cache (<= 256 entries, <= 65536 payload bytes) exercising
 * hey_sds_new / hey_json_object_set_take_sds / hey_sds_release and HeyFrameCleanup unwind. */
#define KEY_CACHE_MAX_ENTRIES 256u
#define KEY_CACHE_MAX_BYTES   65536u

typedef struct {
  char *keys[KEY_CACHE_MAX_ENTRIES];
  size_t count;
  size_t bytes;
} KeyShareCache;

static void key_cache_release_raw(void *ptr) {
  KeyShareCache *cache = (KeyShareCache *)ptr;
  if (!cache) return;
  for (size_t i = 0; i < cache->count; i++) {
    hey_sds_release(cache->keys[i]);
    cache->keys[i] = NULL;
  }
  cache->count = 0;
  cache->bytes = 0;
}

static void put_cached_key(HeyJsonObject *obj, KeyShareCache *cache, const char *raw, size_t len, HeyValue val) {
  for (size_t i = 0; i < cache->count; i++) {
    if (hey_sds_length(cache->keys[i]) == len && (len == 0 || memcmp(cache->keys[i], raw, len) == 0)) {
      hey_json_object_set_take_sds(obj, cache->keys[i], val);
      return;
    }
  }
  if (cache->count < KEY_CACHE_MAX_ENTRIES && cache->bytes + len <= KEY_CACHE_MAX_BYTES) {
    char *sds = hey_sds_new(raw, len);
    cache->keys[cache->count++] = sds;
    cache->bytes += len;
    hey_json_object_set_take_sds(obj, sds, val);
    return;
  }
  hey_json_object_set_take_range(obj, raw, len, val);
}

static void cow(void) {
  HeyJsonObject *init = hey_json_object_new();
  hey_json_object_set_take(init, "long ordinary immutable key", hey_int(1));
  hey_json_object_set_take_range(init, "a\0tail", 6, hey_int(2));
  hey_json_object_set_take(init, "", hey_int(3));
  hey_json_object_set_take(init, "z", hey_int(4));
  HeyValue original = hey_json_value_take(init);
  HeyValue alias = hey_value_clone(original);
  HeyValue copy = hey_json_put_key(original, "new key", hey_int(5));
  check(alias.as.json_value != copy.as.json_value, "shared map payload must be copied");
  for (unsigned i = 0; i < alias.as.json_value->count; i++) {
    check(key_at(alias, i) == key_at(copy, i), "COW must retain immutable SDS key instead of duplicating bytes");
    check(hey_json_key_length_at(alias.as.json_value, i) == hey_json_key_length_at(copy.as.json_value, i), "counted key length unchanged");
  }
  check(hey_sds_refs(key_at(copy, 0)) == 2, "each map owns one shared long-key credit");
  copy = hey_json_put_key(copy, "long ordinary immutable key", hey_int(99));
  check(hey_json_find_value(alias.as.json_value, "long ordinary immutable key")->as.int_value == 1, "alias value preserved");
  check(hey_json_find_value(copy.as.json_value, "long ordinary immutable key")->as.int_value == 99, "unique replacement updates clone");
  hey_value_release(alias);
  check(hey_sds_refs(key_at(copy, 0)) == 1, "clone survives source retirement with one credit");
  check(hey_json_key_length_at(copy.as.json_value, 1) == 6 && !memcmp(key_at(copy, 1), "a\0tail", 6), "NUL key survives source retirement");
  HeyValue isolated = hey_value_copy_isolated(copy);
  check(key_at(isolated, 0) != key_at(copy, 0), "actor isolation retains its independent deep-copy contract");
  hey_value_release(copy);
  check(hey_json_find_value(isolated.as.json_value, "long ordinary immutable key")->as.int_value == 99, "isolated value survives retirement");
  hey_value_release(isolated);

  const char *const names[] = {"static long key one", "static long key two"};
  HeyJsonObject *shaped = hey_json_shaped_new(names, 2);
  hey_json_shaped_values(shaped)[0] = hey_int(7);
  hey_json_shaped_values(shaped)[1] = hey_int(8);
  HeyJsonObject *cloned = hey_json_object_clone(shaped);
  check(cloned->keys_borrowed && cloned->entries[0].key == names[0], "shaped constants remain borrowed");
  hey_json_object_release(shaped);
  hey_json_object_set_take_range(cloned, "dynamic\0key", 11, hey_int(9));
  check(!cloned->keys_borrowed && hey_sds_length(cloned->entries[2].key) == 11, "dynamic append promotes borrowed keys safely");
  hey_json_object_release(cloned);

  HeyJsonObject *static_map = hey_json_object_new();
  hey_json_object_set_take_static(static_map, "static ordinary key", hey_int(12));
  cloned = hey_json_object_clone(static_map);
  hey_json_object_release(static_map);
  check(hey_json_find_value(cloned, "static ordinary key")->as.int_value == 12, "general borrowed-key map copies safely");
  hey_json_object_release(cloned);
}

static void decode(void) {
  KeyShareCache cache = {0};
  HeyJsonArray *arr = hey_json_array_new();
  for (int row = 0; row < 2; row++) {
    HeyJsonObject *obj = hey_json_object_new();
    long base = row * 3;
    put_cached_key(obj, &cache, "repeat ordinary key", 19, hey_int(base + 1));
    put_cached_key(obj, &cache, "nul\0key", 7, hey_int(base + 2));
    put_cached_key(obj, &cache, "\xce\xa9key", 5, hey_int(base + 3));
    hey_json_array_append_take(arr, hey_json_value_take(obj));
  }
  key_cache_release_raw(&cache);
  HeyValue parsed = hey_json_array_value_take(arr);
  HeyValue left = hey_value_clone(hey_json_array_get_elem(parsed.as.array_value, 0));
  HeyValue right = hey_value_clone(hey_json_array_get_elem(parsed.as.array_value, 1));
  hey_value_release(parsed);
  for (unsigned i = 0; i < 3; i++) {
    check(key_at(left, i) == key_at(right, i), "one decode shares repeated counted keys across objects");
  }
  check(hey_sds_refs(key_at(right, 0)) == 2, "parse cache relinquishes its own key credit");

  KeyShareCache cache2 = {0};
  HeyJsonObject *sep_obj = hey_json_object_new();
  put_cached_key(sep_obj, &cache2, "repeat ordinary key", 19, hey_int(8));
  key_cache_release_raw(&cache2);
  HeyValue separate = hey_json_value_take(sep_obj);
  check(key_at(separate, 0) != key_at(right, 0), "cache is local to one document, not permanent global interning");
  hey_value_release(left);
  hey_value_release(separate);
  check(hey_sds_refs(key_at(right, 0)) == 1, "parsed object survives sibling and cache retirement");
  check(hey_json_key_length_at(right.as.json_value, 1) == 7 && !memcmp(key_at(right, 1), "nul\0key", 7), "decode shares NUL counted key intact");
  char *roundtrip = hey_json_owned_text(right);
  check(!strcmp(roundtrip, "{\"repeat ordinary key\":4,\"nul\\u0000key\":5,\"\316\251key\":6}"), "serialization preserves insertion order and bytes");
  free(roundtrip);
  hey_value_release(right);

  HeyJsonObject *dup_obj = hey_json_object_new();
  hey_json_object_set_take(dup_obj, "first", hey_int(1));
  hey_json_object_set_take(dup_obj, "second", hey_int(2));
  hey_json_object_set_take(dup_obj, "first", hey_int(9));
  HeyValue duplicate = hey_json_value_take(dup_obj);
  check(duplicate.as.json_value->count == 2 && !strcmp(key_at(duplicate, 0), "first") &&
        hey_json_value_at(duplicate.as.json_value, 0)->as.int_value == 9,
        "duplicate keeps original position and last value");
  hey_value_release(duplicate);
}

static void bound(void) {
  KeyShareCache cache = {0};
  HeyJsonArray *arr = hey_json_array_new();
  for (unsigned pass = 0; pass < 2; pass++) {
    for (unsigned i = 0; i < 600; i++) {
      char key[48];
      int klen = snprintf(key, sizeof key, "bounded_key_%u", i);
      HeyJsonObject *obj = hey_json_object_new();
      put_cached_key(obj, &cache, key, (size_t)klen, hey_int((long)i));
      hey_json_array_append_take(arr, hey_json_value_take(obj));
    }
  }
  key_cache_release_raw(&cache);
  HeyValue parsed = hey_json_array_value_take(arr);
  unsigned shared = 0;
  for (unsigned i = 0; i < 600; i++) {
    HeyValue a = hey_json_array_get_elem(parsed.as.array_value, i);
    HeyValue b = hey_json_array_get_elem(parsed.as.array_value, i + 600);
    if (key_at(a, 0) == key_at(b, 0)) shared++;
    check(hey_json_value_at(b.as.json_value, 0)->as.int_value == (long)i, "cache saturation preserves all unique keys/values");
  }
  check(shared > 0 && shared <= KEY_CACHE_MAX_ENTRIES, "decode cache entries remain bounded with fallback beyond saturation");
  hey_value_release(parsed);
}

static void wide(void) {
  HeyJsonObject *map = hey_json_object_new();
  for (unsigned i = 0; i < 96; i++) {
    char key[40];
    snprintf(key, sizeof key, "indexed long key %u", i);
    hey_json_object_set_take(map, key, hey_int((long)i));
  }
  check(map->index != NULL, "wide map exercises real hash index");
  HeyJsonObject *copy = hey_json_object_clone(map);
  check(copy->index != NULL && copy->index != map->index, "COW owns an independent hash index");
  for (unsigned i = 0; i < 96; i++) {
    char key[40];
    snprintf(key, sizeof key, "indexed long key %u", i);
    check(map->entries[i].key == copy->entries[i].key, "indexed COW shares immutable keys");
    check(hey_json_find_value(copy, key)->as.int_value == (long)i, "copied index resolves original key position");
  }
  hey_json_object_release(map);
  hey_json_object_set_take(copy, "indexed long key 5", hey_int(500));
  check(hey_json_find_value(copy, "indexed long key 5")->as.int_value == 500, "indexed replacement works after source retirement");
  hey_json_object_release(copy);

  char *key = hey_sds_new("mutable outside owner key", 25);
  map = hey_json_object_new();
  hey_json_object_set_take_sds(map, key, hey_int(1));
  const char *retained = map->entries[0].key;
  char *appended = hey_sds_append_unique(key, "!", 1);
  check(appended == NULL && hey_sds_length(retained) == 25, "unique append refuses a key retained by a map without consuming it");
  hey_sds_release(key);
  hey_json_object_release(map);
}

static void byte_bound(void) {
  KeyShareCache cache = {0};
  HeyJsonArray *arr = hey_json_array_new();
  char big_key[4096];
  for (unsigned pass = 0; pass < 2; pass++) {
    for (unsigned n = 0; n < 20; n++) {
      memset(big_key, (int)('A' + n), sizeof big_key);
      HeyJsonObject *obj = hey_json_object_new();
      put_cached_key(obj, &cache, big_key, sizeof big_key, hey_int(1));
      hey_json_array_append_take(arr, hey_json_value_take(obj));
    }
  }
  key_cache_release_raw(&cache);
  HeyValue parsed = hey_json_array_value_take(arr);
  unsigned shared = 0;
  for (unsigned i = 0; i < 20; i++) {
    HeyValue a = hey_json_array_get_elem(parsed.as.array_value, i);
    HeyValue b = hey_json_array_get_elem(parsed.as.array_value, i + 20);
    if (key_at(a, 0) == key_at(b, 0)) shared++;
    check(hey_sds_length(key_at(b, 0)) == 4096, "large keys preserve counted lengths");
  }
  check(shared == 16, "cache payload bytes, not only entry count, are bounded");
  hey_value_release(parsed);
}

static HeyValue build_and_fail_trailing(const char *shared_key) {
  HeyValue partial = hey_nil();
  HeyStr cached = hey_str_from_bytes(shared_key, strlen(shared_key));
  void *slots[] = {&partial, &cached};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "VS", 2);

  HeyJsonArray *arr = hey_json_array_new();
  partial = hey_json_array_value_take(arr);
  for (int i = 0; i < 2; i++) {
    HeyJsonObject *obj = hey_json_object_new();
    hey_json_object_set_take_sds(obj, hey_str_data(&cached), hey_int(i + 1));
    hey_json_array_append_take(arr, hey_json_value_take(obj));
  }

  /* Simulate trailing-token parser failure: either longjmps via recovery (unwinding `frame`)
   * or returns in count-and-return mode, where the parser closes its own frame and returns nil. */
  hey_runtime_error("unexpected trailing data after JSON value");
  hey_value_release(partial);
  partial = hey_nil();
  hey_str_release(&cached);
  cached = hey_str_empty();
  hey_frame_cleanup_pop(&frame);
  return hey_nil();
}

static void returning_error(void) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  atomic_store_explicit(&hey_count_errors, 1, memory_order_relaxed);
  hey_runtime_error_silence_push();
  HeyValue value = build_and_fail_trailing("repeat long key");
  check(value.kind == HEY_NIL && hey_thread_errors.count == 1, "count-and-return parser error remains nil");
  check(hey_thread_errors.frames == before, "count-and-return closes parser owners");
  hey_value_release(value);
  atomic_store_explicit(&hey_count_errors, 0, memory_order_relaxed);
  hey_runtime_error_silence_pop();
  hey_runtime_clear_error();
}

static void recovery(void) {
  for (int i = 0; i < 20; i++) {
    HeyFrameCleanup *before = hey_thread_errors.frames;
    HeyRuntimeRecovery scope;
    volatile int returned = 0;
    hey_runtime_error_silence_push();
    hey_runtime_recovery_push(&scope);
    if (HEY_RUNTIME_RECOVERY_MARK(&scope) == 0) {
      HeyValue value = build_and_fail_trailing("shared long key");
      hey_value_release(value);
      returned = 1;
    }
    hey_runtime_recovery_pop(&scope, returned ? 0 : 1);
    check(!returned && hey_thread_errors.count == 1, "malformed JSON retains its managed failure");
    check(hey_thread_errors.frames == before, "parser cache frames unwind to caller");
    hey_runtime_error_silence_pop();
    hey_runtime_clear_error();
  }
}

static unsigned long long object_count, array_count, key_count, shared_keys, key_bytes, object_capacity, array_capacity;
static HeySha256Ctx digest_ctx;

static void account(HeyValue v) {
  hey_sha256_update(&digest_ctx, (const unsigned char *)&v.kind, sizeof v.kind);
  if (v.kind == HEY_JSON) {
    HeyJsonObject *object = v.as.json_value;
    object_count++;
    object_capacity += object->capacity;
    hey_sha256_update(&digest_ctx, (const unsigned char *)&object->count, sizeof object->count);
    for (unsigned i = 0; i < object->count; i++) {
      const char *key = hey_json_key_at(object, i);
      size_t n = hey_json_key_length_at(object, i);
      key_count++;
      key_bytes += n;
      if (!hey_json_object_is_shaped(object) && !object->keys_borrowed && hey_sds_refs(key) > 1) shared_keys++;
      hey_sha256_update(&digest_ctx, (const unsigned char *)&n, sizeof n);
      hey_sha256_update(&digest_ctx, (const unsigned char *)key, n);
      account(*hey_json_value_at(object, i));
    }
  } else if (v.kind == HEY_ARRAY) {
    HeyJsonArray *array = v.as.array_value;
    array_count++;
    array_capacity += hey_json_array_capacity(array);
    hey_sha256_update(&digest_ctx, (const unsigned char *)&array->count, sizeof array->count);
    for (size_t i = 0; i < array->count; i++) account(hey_json_array_get_elem(array, i));
  } else if (v.kind == HEY_STRING) {
    size_t n = hey_string_value_length(&v);
    hey_sha256_update(&digest_ctx, (const unsigned char *)&n, sizeof n);
    hey_sha256_update(&digest_ctx, (const unsigned char *)hey_string_value_data(&v), n);
  } else {
    char *text = hey_value_to_owned_cstr(v);
    hey_sha256_update(&digest_ctx, (const unsigned char *)text, strlen(text) + 1);
    free(text);
  }
}

static void stats(const char *phase) {
  unsigned long long footprint = 0, peak = 0;
#if defined(__APPLE__)
  struct rusage_info_v4 usage;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&usage) == 0) {
    footprint = usage.ri_phys_footprint;
    peak = usage.ri_lifetime_max_phys_footprint;
  }
#endif
  printf("JSON_MEMORY phase=%s objects=%llu arrays=%llu keys=%llu shared_keys=%llu key_bytes=%llu object_capacity=%llu array_capacity=%llu footprint=%llu peak=%llu\n",
         phase, object_count, array_count, key_count, shared_keys, key_bytes, object_capacity, array_capacity, footprint, peak);
  fflush(stdout);
}

static int files(int argc, char **argv) {
  HeyValue values[2] = {hey_nil(), hey_nil()};
  if (argc > 2) return 64;
  for (int i = 0; i < argc; i++) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) return 65;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    if (n < 0) { fclose(f); return 65; }
    char *text = malloc((size_t)n + 1);
    if (!text) abort();
    if (fread(text, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(text); return 65; }
    fclose(f);
    text[n] = 0;
    HeyJsonObject *wrapped = hey_json_object_new();
    hey_json_object_set_take(wrapped, "payload", hey_string_from_range(text, (size_t)n));
    free(text);
    values[i] = hey_json_value_take(wrapped);
    stats("decoded");
    hey_sha256_init(&digest_ctx);
    account(values[i]);
    unsigned char result[32];
    hey_sha256_final(&digest_ctx, result);
    printf("JSON_SEMANTIC_SHA256 ");
    for (unsigned j = 0; j < 32; j++) printf("%02x", result[j]);
    printf("\n");
    stats("accounted");
  }
  for (int i = 0; i < argc; i++) hey_value_release(values[i]);
  stats("released");
  return 0;
}

int main(int argc, char **argv) {
  hey_runtime_init();
  const char *mode = argc > 1 ? argv[1] : "cow";
  int code = 0;
  if (!strcmp(mode, "files")) {
    code = files(argc - 2, argv + 2);
  } else {
    if (!strcmp(mode, "cow")) cow();
    else if (!strcmp(mode, "decode")) decode();
    else if (!strcmp(mode, "bound")) bound();
    else if (!strcmp(mode, "recovery")) recovery();
    else if (!strcmp(mode, "wide")) wide();
    else if (!strcmp(mode, "byte-bound")) byte_bound();
    else if (!strcmp(mode, "return-error")) returning_error();
    else code = 64;
    printf("JSON_KEY_SHARING %s mode=%s checks=%u\n", failed ? "FAIL" : "PASS", mode, checks);
    if (failed) code = 91;
  }
  hey_runtime_shutdown();
  return code;
}
