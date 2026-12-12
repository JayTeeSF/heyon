#!/usr/bin/env bash
# Every String operation reads the length the String already stores (JytStr.length or a boxed String's
# jyt_string_value_length) and never rescans its bytes with strlen. A String may hold a NUL byte: a rescan stops
# there, so a rescan is both slower (O(n)) and wrong. This gate calls the runtime entry points that compiled code
# calls, with Strings that contain NUL, and checks the results byte for byte. It also counts the CPU
# instructions of boxing and indexing a 1 MiB String: with the stored length that is constant-time work;
# a rescan costs at least one instruction per byte.
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="${BUILD_DIR:-$ROOT/build/gate-string-length-stored}"
rm -rf "$OUT"; mkdir -p "$OUT"

cat >"$OUT/check.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include "jyt_runtime.h"
#ifdef __APPLE__
#include <libproc.h>
#endif

static int failures = 0;

static void expect_bytes(const char *label, const char *got, size_t got_length, const char *want, size_t want_length) {
  if (got_length == want_length && memcmp(got, want, want_length) == 0) { printf("ok   %s\n", label); return; }
  failures++;
  printf("FAIL %s: got %zu bytes, want %zu bytes\n", label, got_length, want_length);
}
static void expect_str(const char *label, const JytStr *got, const char *want, size_t want_length) {
  expect_bytes(label, jyt_str_data(got), jyt_str_length(got), want, want_length);
}
static void expect_box_str(const char *label, const JytValue *got, const char *want, size_t want_length) {
  expect_bytes(label, jyt_string_value_data(got), jyt_string_value_length(got), want, want_length);
}
static void expect_long(const char *label, long got, long want) {
  if (got == want) { printf("ok   %s\n", label); return; }
  failures++;
  printf("FAIL %s: got %ld, want %ld\n", label, got, want);
}

static size_t says_value_bytes(JytValue *val, char *out, size_t cap) {
  char path[] = "/tmp/hey-gate-string-length-XXXXXX";
  int fd = mkstemp(path);
  fflush(stdout);
  int saved = dup(1);
  dup2(fd, 1);
  jyt_llvm_says_value(val);
  fflush(stdout);
  dup2(saved, 1);
  close(saved);
  lseek(fd, 0, SEEK_SET);
  ssize_t n = read(fd, out, cap);
  close(fd);
  unlink(path);
  return n < 0 ? 0 : (size_t)n;
}

static unsigned long long instructions_now(void) {
#ifdef __APPLE__
  struct rusage_info_v4 info;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&info) != 0) return 0;
  return info.ri_instructions;
#else
  return 0;
#endif
}

int main(void) {
  jyt_runtime_init();
  JytStr nul = jyt_str_from_bytes("a\0b", 3);

  /* Boxing a JytStr (MIR's str -> boxed adapter, jyt_llvm_string_box). */
  JytValue *boxed = jyt_llvm_string_box(&nul);
  expect_box_str("box JytStr keeps NUL", boxed, "a\0b", 3);

  /* JSON encode keeps NUL (\u0000). */
  JytValue json_val = jyt_json_stringify(jyt_value_clone(*boxed));
  expect_box_str("JSON encode keeps NUL", &json_val, "\"a\\u0000b\"", 10);
  jyt_value_release(json_val);

  /* JytStr owned append (the primitive pure-Hey join lowers to) with a separator that holds NUL. */
  JytStr jacc = jyt_str_from_bytes("x", 1);
  JytStr jsep = jyt_str_from_bytes("-\0-", 3);
  JytStr jy = jyt_str_from_bytes("y", 1);
  jacc = jyt_llvm_string_append_owned(&jacc, &jsep);
  jacc = jyt_llvm_string_append_owned(&jacc, &jy);
  expect_str("join append_owned separator keeps NUL", &jacc, "x-\0-y", 5);
  jyt_llvm_string_release(&jacc);

  /* starts_with? at an index, with NUL prefixes. */
  JytValue *subj = jyt_llvm_string_range_value("xa\0b", 4);
  JytValue *pref_diff = jyt_llvm_string_range_value("a\0c", 3);
  JytValue *pref_same = jyt_llvm_string_range_value("a\0b", 3);
  JytValue *idx0 = jyt_llvm_int_value(0), *idx1 = jyt_llvm_int_value(1);
  expect_long("starts_with_at: NUL prefix that differs after NUL", jyt_llvm_text_starts_with_at_boxed_i64(subj, pref_diff, idx1), 0);
  expect_long("starts_with_at: NUL prefix that matches", jyt_llvm_text_starts_with_at_boxed_i64(subj, pref_same, idx1), 1);
  expect_long("starts_with_at boxed: NUL prefix that differs after NUL", jyt_llvm_text_starts_with_at_boxed_i64(boxed, pref_diff, idx0), 0);
  jyt_llvm_release_value_ptr(subj); jyt_llvm_release_value_ptr(pref_diff); jyt_llvm_release_value_ptr(pref_same);
  jyt_llvm_release_value_ptr(idx0); jyt_llvm_release_value_ptr(idx1);

  /* Map keys that hold NUL: put, has?, get, says, delete. */
  JytValue *object = jyt_llvm_json_object_literal_seed_value(2);
  JytValue *v1 = jyt_llvm_string_range_value("v1", 2), *v2 = jyt_llvm_string_range_value("v2", 2);
  JytValue *ka = jyt_llvm_string_range_value("a", 1);
  JytValue *obj1 = jyt_llvm_json_put_value(object, boxed, v1); jyt_llvm_release_value_ptr(object);
  JytValue *obj2 = jyt_llvm_json_put_value(obj1, ka, v2); jyt_llvm_release_value_ptr(obj1);
  expect_long("map: two keys", jyt_llvm_json_len_i64(obj2), 2);
  expect_long("map: has? NUL key", jyt_llvm_json_has_value_i64(obj2, boxed), 1);
  JytValue *got_nul = jyt_llvm_json_get_value(obj2, boxed);
  char printed[64];
  size_t printed_length = says_value_bytes(got_nul, printed, sizeof printed);
  expect_bytes("says m[NUL key] reads that key", printed, printed_length, "v1\n", 3);
  jyt_llvm_release_value_ptr(got_nul);
  JytValue *deleted = jyt_llvm_json_delete_value(obj2, boxed);
  expect_long("delete NUL key removes only it", jyt_llvm_json_len_i64(deleted), 1);
  expect_long("delete NUL key keeps \"a\"", jyt_llvm_json_has_value_i64(deleted, ka), 1);
  jyt_llvm_release_value_ptr(v1); jyt_llvm_release_value_ptr(v2); jyt_llvm_release_value_ptr(ka);
  jyt_llvm_release_value_ptr(obj2); jyt_llvm_release_value_ptr(deleted);

  /* text(bytes) and byte_at past a NUL, and boxed -> JytStr unbox. */
  JytValue *utf8 = jyt_llvm_string_range_value("utf-8", 5);
  JytValue *nul_bytes = jyt_llvm_bytes_encoding_value(boxed, utf8);
  JytValue *decoded = jyt_llvm_text_encoding_boxed_value(nul_bytes, utf8);
  expect_box_str("text(bytes) keeps NUL", decoded, "a\0b", 3);
  JytValue *idx2 = jyt_llvm_int_value(2);
  expect_long("byte_at after NUL", jyt_llvm_text_byte_at_boxed_i64(boxed, idx2), 98);
  JytStr unboxed = jyt_llvm_string_unbox(boxed);
  expect_str("box -> JytStr unbox keeps NUL", &unboxed, "a\0b", 3);
  jyt_llvm_string_release(&unboxed);
  jyt_llvm_release_value_ptr(utf8); jyt_llvm_release_value_ptr(nul_bytes);
  jyt_llvm_release_value_ptr(decoded); jyt_llvm_release_value_ptr(idx2);

  /* Crypto compares every byte of a String, past a NUL. */
  JytValue left = jyt_string_from_range("a\0b", 3), right = jyt_string_from_range("a\0c", 3);
  JytValue *cte = jyt_llvm_crypto_constant_time_equal_value(&left, &right);
  expect_long("Crypto.constant_time_equal? sees bytes after NUL", cte->as.bool_value, 0);
  jyt_llvm_release_value_ptr(cte); jyt_value_release(left); jyt_value_release(right);

  /* JytStr concat, equal, find, split on NUL. */
  JytStr tail_c = jyt_str_from_bytes("\0c", 2);
  JytStr cat = jyt_llvm_string_concat(&nul, &tail_c);
  expect_str("concat keeps NUL", &cat, "a\0b\0c", 5);
  jyt_llvm_string_release(&cat);
  JytStr nul_c = jyt_str_from_bytes("a\0c", 3);
  expect_long("== sees bytes after NUL", jyt_llvm_string_equal(&nul, &nul_c), 0);
  JytValue *needle_b = jyt_llvm_string_range_value("b", 1);
  expect_long("find after NUL", jyt_llvm_value_find_i64(boxed, needle_b), 2);
  jyt_llvm_release_value_ptr(needle_b);
  JytStr sep_nul = jyt_str_from_bytes("\0", 1);
  JytValue *parts = jyt_llvm_split_str_value(&nul, &sep_nul);
  expect_long("split on NUL", jyt_llvm_json_len_i64(parts), 2);
  jyt_llvm_release_value_ptr(parts);

  /* Cost: Text.byte_at near the end of a 1 MiB String & boxing a 1 MiB JytStr. */
  size_t big_length = (size_t)1 << 20;
  char *bytes = malloc(big_length);
  memset(bytes, 'x', big_length);
  JytStr big = jyt_str_from_bytes(bytes, big_length);
  free(bytes);
  unsigned long long before = instructions_now();
  JytValue *big_box = jyt_llvm_string_box(&big);
  unsigned long long box_spent = instructions_now() - before;
  expect_long("box 1 MiB keeps length", (long)jyt_string_value_length(big_box), (long)big_length);
  if (before != 0) {
    printf("boxing a 1 MiB JytStr: %llu instructions\n", box_spent);
    expect_long("boxing 1 MiB costs under 20000 instructions", box_spent < 20000, 1);
  }
  JytValue *end_idx = jyt_llvm_int_value((long)big_length - 1);
  before = instructions_now();
  long last = jyt_llvm_text_byte_at_boxed_i64(big_box, end_idx);
  unsigned long long idx_spent = instructions_now() - before;
  expect_long("byte_at at the end of 1 MiB", last, 'x');
  if (before != 0) {
    printf("byte_at at the end of a 1 MiB String: %llu instructions\n", idx_spent);
    expect_long("byte_at at the end of 1 MiB costs under 20000 instructions", idx_spent < 20000, 1);
  }
  jyt_llvm_release_value_ptr(end_idx);
  jyt_llvm_release_value_ptr(big_box);
  jyt_llvm_string_release(&big);
  jyt_llvm_release_value_ptr(boxed);
  jyt_llvm_string_release(&nul);
  jyt_runtime_shutdown();
  if (failures) { printf("string_length_stored=FAIL (%d)\n", failures); return 1; }
  puts("string_length_stored=PASS");
  return 0;
}
C

OPENSSL_PREFIX="$(brew --prefix openssl@3 2>/dev/null || true)"
CFLAGS=(-O2 -g -Wall -Wextra -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -pthread -Iruntime -DHEY_VERSION='"string-length-gate"')
LIBS=(-pthread)
if [ -n "$OPENSSL_PREFIX" ]; then
  CFLAGS+=("-I$OPENSSL_PREFIX/include")
  LIBS+=("-L$OPENSSL_PREFIX/lib" "-Wl,-rpath,$OPENSSL_PREFIX/lib" -lssl -lcrypto)
else
  LIBS+=(-lssl -lcrypto)
fi
"${CC:-cc}" "${CFLAGS[@]}" -c runtime/jyt_runtime_bundle.c -o "$OUT/runtime.o"
LIBS+=($(sh "$ROOT/tools/native_link_libs.sh"))
"${CC:-cc}" -O0 -g -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -Iruntime "$OUT/check.c" "$OUT/runtime.o" "${LIBS[@]}" -o "$OUT/check"
"$OUT/check"
