/* Package 16 stdlib semantics in the runtime, driven by test/gate_stdlib_semantics.sh. Each check prints nothing
 * when it passes and a FAIL line when it does not; the last line is the pass and failure count.
 * - command (L-CLI-04): the text form always runs /bin/sh, so shell syntax means the same thing in every command;
 *   the argument-list form never meets a shell, so metacharacters reach the program as plain bytes.
 * - Files (C14): a file holding NUL bytes reads in full.
 * - Env (L-LAN-09): a variable set to the empty string differs from an absent one.
 * - Crypto (L-IMP-29): Argon2id matches RFC 9106 section 5.3; password hashes are PHC strings that verify, refuse a
 *   wrong password, report needs_rehash for a lower cost, and fail fast on a corrupt stored hash.
 * - Map keys (docket Q1): Int keys, big ones included, and String keys are distinct keys; any other kind fails fast. */
#define _POSIX_C_SOURCE 200809L
#include "jyt_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int passes = 0, failures = 0;
#define CHECK(cond, ...) do { if (cond) passes++; else { failures++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static JytValue field(JytValue object, const char *key) {
  return jyt_json_get_key(jyt_value_clone(object), key);
}

static JytValue argv2(const char *a, const char *b) {
  return jyt_json_push(jyt_json_push(jyt_json_empty_array(), jyt_string(a)), jyt_string(b));
}

static void verify_corrupt(void) { jyt_value_release(hey_crypto_verify_password_builtin(jyt_string("pw"), jyt_string("$argon2id$v=19$m=99999999,t=2,p=1$AAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAA"))); }

static void float_key(void) { jyt_value_release(jyt_json_put(jyt_json_empty_object(), jyt_float(1.5), jyt_int(1))); }

static char nul_path[4096];
static void read_text_nul(void) { jyt_value_release(jyt_read_text_builtin(jyt_string(nul_path))); }

static void fetch_absent(void) { jyt_value_release(jyt_env_fetch_builtin(jyt_string("HEY_F_ABSENT_VARIABLE"))); }

int main(int argc, char **argv) {
  (void)argc;
  jyt_runtime_init();
  const char *dir = argv[1];

  /* command(text) is the shell form: `exit 3` is shell syntax with no program named exit. */
  JytValue r = jyt_command_builtin(jyt_string("exit 3"));
  JytValue code = field(r, "exit");
  CHECK(code.kind == JYT_INT && code.as.int_value == 3, "command('exit 3') exit was %ld", code.kind == JYT_INT ? code.as.int_value : -999L);
  jyt_value_release(code);
  jyt_value_release(r);
  /* The same text with or without a metacharacter means the same thing: both run through the shell. */
  r = jyt_command_builtin(jyt_string("FOO=bar env"));
  JytValue out = field(r, "stdout");
  CHECK(out.kind == JYT_STRING && strstr(out.as.str.data, "FOO=bar") != NULL, "command('FOO=bar env') did not run in a shell");
  jyt_value_release(out);
  jyt_value_release(r);

  /* The argument-list form never meets a shell. */
  r = jyt_command_argv_builtin(argv2("echo", "$HOME;exit 7|*"));
  out = field(r, "stdout");
  code = field(r, "exit");
  CHECK(out.kind == JYT_STRING && strcmp(out.as.str.data, "$HOME;exit 7|*\n") == 0, "command_argv interpreted its argument: %s",
        out.kind == JYT_STRING ? out.as.str.data : "?");
  CHECK(code.kind == JYT_INT && code.as.int_value == 0, "command_argv exit");
  jyt_value_release(out);
  jyt_value_release(code);
  jyt_value_release(r);

  /* A file holding NUL bytes reads in full. */
  char path[4096];
  snprintf(path, sizeof(path), "%s/nul.bin", dir);
  FILE *f = fopen(path, "wb");
  fwrite("a\0b\0c", 1, 5, f);
  fclose(f);
  JytValue text = jyt_read(jyt_string(path));
  CHECK(text.kind == JYT_STRING && text.as.str.length == 5 && memcmp(text.as.str.data, "a\0b\0c", 5) == 0,
        "read of a NUL file gave %zu bytes", text.kind == JYT_STRING ? text.as.str.length : (size_t)0);
  jyt_value_release(text);
JytValue as_bytes = jyt_read_bytes_builtin(jyt_string(path));
CHECK(as_bytes.kind == JYT_BYTES && as_bytes.as.bytes_value.length == 5 && memcmp(as_bytes.as.bytes_value.data, "a\0b\0c", 5) == 0, "read_bytes of a NUL file");
jyt_value_release(as_bytes);
snprintf(nul_path, sizeof(nul_path), "%s", path);
{
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    const char *message = jyt_runtime_last_error_message();
    CHECK(message && strstr(message, "found a NUL byte"), "read_text of a NUL file: %s", message ? message : "(none)");
    jyt_runtime_clear_error();
  } else {
    read_text_nul();
    jyt_runtime_recovery_pop(&recovery, 0);
    CHECK(0, "read_text of a NUL file did not fail");
  }
}

/* Env: empty is not absent. */
setenv("HEY_F_EMPTY_VARIABLE", "", 1);
unsetenv("HEY_F_ABSENT_VARIABLE");
CHECK(hey_truthy_release(jyt_env_has_builtin(jyt_string("HEY_F_EMPTY_VARIABLE"))), "an empty variable is set");
CHECK(!hey_truthy_release(jyt_env_has_builtin(jyt_string("HEY_F_ABSENT_VARIABLE"))), "an absent variable is not set");
JytValue empty = jyt_env_fetch_builtin(jyt_string("HEY_F_EMPTY_VARIABLE"));
CHECK(empty.kind == JYT_STRING && empty.as.str.length == 0, "fetch of an empty variable gives the empty String");
jyt_value_release(empty);
{
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    const char *message = jyt_runtime_last_error_message();
    CHECK(message && strstr(message, "HEY_F_ABSENT_VARIABLE is not set"), "fetch of an absent variable: %s", message ? message : "(none)");
    jyt_runtime_clear_error();
  } else {
    fetch_absent();
    jyt_runtime_recovery_pop(&recovery, 0);
    CHECK(0, "fetch of an absent variable did not fail");
  }
}

/* Argon2id, RFC 9106 section 5.3: password 32 x 0x01, salt 16 x 0x02, secret 8 x 0x03, ad 12 x 0x04, t=3, m=32, p=4. */
{
  unsigned char password[32], salt[16], secret[8], ad[12], tag[32];
  memset(password, 1, sizeof(password)); memset(salt, 2, sizeof(salt)); memset(secret, 3, sizeof(secret)); memset(ad, 4, sizeof(ad));
  static const unsigned char want[32] = {0x0d, 0x64, 0x0d, 0xf5, 0x8d, 0x78, 0x76, 0x6c, 0x08, 0xc0, 0x37, 0xa3, 0x4a, 0x8b, 0x53, 0xc9,
                                         0xd0, 0x1e, 0xf0, 0x45, 0x2d, 0x75, 0xb6, 0x5e, 0xb5, 0x25, 0x20, 0xe9, 0x6b, 0x01, 0xe6, 0x59};
  int ok = jyt_crypto_argon2id_raw(password, sizeof(password), salt, sizeof(salt), secret, sizeof(secret), ad, sizeof(ad), 3, 32, 4, tag, sizeof(tag));
  CHECK(ok && memcmp(tag, want, sizeof(want)) == 0, "Argon2id RFC 9106 vector");
}
JytValue stored = hey_crypto_hash_password_builtin(jyt_string("correct horse"));
CHECK(stored.kind == JYT_STRING && strncmp(stored.as.str.data, "$argon2id$v=19$m=19456,t=2,p=1$", 31) == 0, "PHC string %s",
      stored.kind == JYT_STRING ? stored.as.str.data : "?");
CHECK(hey_truthy_release(hey_crypto_verify_password_builtin(jyt_string("correct horse"), jyt_value_clone(stored))), "verify the right password");
CHECK(!hey_truthy_release(hey_crypto_verify_password_builtin(jyt_string("correct horsf"), jyt_value_clone(stored))), "refuse a wrong password");
CHECK(!hey_truthy_release(hey_crypto_needs_rehash_builtin(jyt_value_clone(stored))), "a fresh hash needs no rehash");
JytValue again = hey_crypto_hash_password_builtin(jyt_string("correct horse"));
CHECK(!hey_truthy_release(jyt_eq(jyt_value_clone(stored), jyt_value_clone(again))), "two hashes of one password differ (fresh salt)");
jyt_value_release(again);
jyt_value_release(stored);
CHECK(hey_truthy_release(hey_crypto_needs_rehash_builtin(jyt_string("$argon2id$v=19$m=4096,t=3,p=1$c29tZXNhbHRzb21lc2FsdA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))),
      "a lower memory cost needs a rehash");
{
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    const char *message = jyt_runtime_last_error_message();
    CHECK(message && strstr(message, "not an Argon2id PHC string"), "corrupt stored hash: %s", message ? message : "(none)");
    jyt_runtime_clear_error();
  } else {
    verify_corrupt();
    jyt_runtime_recovery_pop(&recovery, 0);
    CHECK(0, "a stored hash asking for 99 GB was accepted");
  }
}

/* Map keys: Int and String keys are distinct; big Ints are keys too. */
{
  JytValue big;
  jyt_bigint_parse_decimal("18446744073709551616", 20, &big);
  char ff_text[] = "\xff" "x";
  JytValue m = jyt_json_put(jyt_json_empty_object(), jyt_int(1), jyt_string("a"));
  m = jyt_json_put(m, jyt_string("1"), jyt_string("b"));
  m = jyt_json_put(m, jyt_value_clone(big), jyt_string("c"));
  m = jyt_json_put(m, jyt_string_from_range(ff_text, 2), jyt_string("d"));
  m = jyt_json_put(m, jyt_int(1), jyt_string("a2"));
  JytValue v = jyt_json_get(jyt_value_clone(m), jyt_int(1));
  CHECK(v.kind == JYT_STRING && strcmp(v.as.str.data, "a2") == 0, "get Int key 1");
  jyt_value_release(v);
  v = jyt_json_get(jyt_value_clone(m), jyt_string("1"));
  CHECK(v.kind == JYT_STRING && strcmp(v.as.str.data, "b") == 0, "get String key \"1\"");
  jyt_value_release(v);
  v = jyt_json_get(jyt_value_clone(m), jyt_value_clone(big));
  CHECK(v.kind == JYT_STRING && strcmp(v.as.str.data, "c") == 0, "get big Int key");
  jyt_value_release(v);
  v = jyt_json_get(jyt_value_clone(m), jyt_string_from_range(ff_text, 2));
  CHECK(v.kind == JYT_STRING && strcmp(v.as.str.data, "d") == 0, "get a String key that starts with 0xFF");
  jyt_value_release(v);
  CHECK(!hey_truthy_release(hey_json_has(jyt_value_clone(m), jyt_int(2))), "has? an absent Int key");
  JytValue keys = jyt_json_keys(jyt_value_clone(m));
  char *keys_text = jyt_value_to_owned_cstr(keys);
    JytKind kinds[4];
    size_t lengths[4] = {0, 0, 0, 0};
    for (int i = 0; i < 4; i++) {
      JytValue k = jyt_json_get(jyt_value_clone(keys), jyt_int(i));
      kinds[i] = k.kind;
      if (k.kind == JYT_STRING) lengths[i] = k.as.str.length;
      jyt_value_release(k);
    }
    CHECK(kinds[0] == JYT_INT && kinds[1] == JYT_STRING && kinds[2] == JYT_BIGINT && kinds[3] == JYT_STRING && lengths[3] == 2,
          "keys keep their kinds and insertion order: %s", keys_text);
  free(keys_text);
  jyt_value_release(keys);
  char *shown = jyt_value_to_owned_cstr(m);
  CHECK(strncmp(shown, "{1:\"a2\",\"1\":\"b\",18446744073709551616:\"c\"", 40) == 0, "display %s", shown);
  free(shown);
  JytValue deleted = jyt_json_delete(jyt_value_clone(m), jyt_int(1));
  CHECK(!hey_truthy_release(hey_json_has(jyt_value_clone(deleted), jyt_int(1))) &&
        hey_truthy_release(hey_json_has(jyt_value_clone(deleted), jyt_string("1"))), "delete an Int key keeps the String key");
  jyt_value_release(deleted);
  jyt_value_release(m);
  jyt_value_release(big);
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    const char *message = jyt_runtime_last_error_message();
    CHECK(message && strstr(message, "a Map key must be a String or an Int") && strstr(message, "not Float"), "Float key: %s", message ? message : "(none)");
    jyt_runtime_clear_error();
  } else {
    float_key();
    jyt_runtime_recovery_pop(&recovery, 0);
    CHECK(0, "a Float Map key was accepted");
  }
}

  printf("%s: %d passed, %d failed\n", failures ? "FAIL" : "ok", passes, failures);
  return failures ? 1 : 0;
}
