/* Big-integer runtime cases (L-LAN-30 big-integer runtime design), driven
 * by test/check_jyt_bigint.rb, which feeds one operation per line on stdin and compares every answer with Ruby's
 * Integer. A line is `op a b`; the answer line is `<decimal> <form>`, where form is small (JYT_INT) or big
 * (JYT_BIGINT), or `error` when the runtime reported an error. Every result is also checked against the
 * canonical invariant, and printed through the same text paths a program uses (to_s and JSON). */
#define _POSIX_C_SOURCE 200809L
#include "jyt_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JytValue parse(const char *text) {
  JytValue v;
  if (!jyt_bigint_parse_decimal(text, strlen(text), &v)) {
    printf("bad-input %s\n", text);
    exit(2);
  }
  return v;
}

static void answer(JytValue v) {
  if (jyt_runtime_error_count()) {
    printf("error\n");
    jyt_runtime_clear_error();
    jyt_value_release(v);
    return;
  }
  if (!jyt_int_is_canonical(v)) {
    printf("NONCANONICAL\n");
    jyt_value_release(v);
    return;
  }
  char *text = jyt_value_to_owned_cstr(v);
  JytValue json = jyt_json_stringify(jyt_value_clone(v));
  const char *json_text = json.kind == JYT_STRING ? json.as.str.data : "?";
  if (strcmp(text, json_text) != 0) printf("JSON-DIFFERS %s %s\n", text, json_text);
  printf("%s %s\n", text, v.kind == JYT_BIGINT ? "big" : "small");
  free(text);
  jyt_value_release(json);
  jyt_value_release(v);
}

/* Text operands travel hex-encoded (`-` is the empty text) so any byte, space or NUL can be tested. */
static JytValue text_arg(const char *hex) {
  char bytes[15000];
  size_t n = 0;
  if (strcmp(hex, "-") != 0) {
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
      unsigned v = 0;
      sscanf(hex + i, "%2x", &v);
      bytes[n++] = (char)v;
    }
  }
  return jyt_string_from_range(bytes, n);
}

static int is_text_op(const char *op) {
  return !strcmp(op, "toi") || !strcmp(op, "tofs") || !strcmp(op, "iparse") || !strcmp(op, "fparse") || !strcmp(op, "fmul") || !strcmp(op, "fdiv") || !strcmp(op, "jsonrt");
}

static void float_answer(JytValue f) {
  if (f.kind == JYT_NIL) printf("nil\n");
  else if (f.kind == JYT_FLOAT) printf("%.17g float\n", f.as.float_value);
  else answer(f);
}

static void run_case(const char *op, JytValue x, JytValue y) {
  if (!strcmp(op, "jsonrt")) {
    JytValue text = jyt_json_stringify(hey_json_parse(x));
    printf("%s text\n", text.as.str.data);
    jyt_value_release(text);
    jyt_value_release(y);
    return;
  }
  if (!strcmp(op, "toi")) { answer(jyt_to_i_builtin(x)); return; }
  if (!strcmp(op, "iparse")) { JytValue v = jyt_int_parse_builtin(x); if (v.kind == JYT_NIL) printf("nil\n"); else answer(v); return; }
  if (!strcmp(op, "tofs")) { float_answer(jyt_to_f_builtin(x)); return; }
  if (!strcmp(op, "fparse")) { float_answer(jyt_float_parse_builtin(x)); return; }
  if (!strcmp(op, "fmul")) { float_answer(jyt_mul(jyt_to_f_builtin(x), jyt_to_f_builtin(y))); return; }
  if (!strcmp(op, "fdiv")) { float_answer(jyt_div_op(jyt_to_f_builtin(x), jyt_to_f_builtin(y))); return; }
  if (!strcmp(op, "neg")) { answer(jyt_neg(x)); return; }
  if (!strcmp(op, "parse")) { answer(x); return; }
  if (!strcmp(op, "tof")) {
    JytValue f = jyt_to_f_builtin(x);
    if (jyt_runtime_error_count()) { jyt_runtime_clear_error(); printf("error\n"); }
    else printf("%.17g float\n", f.as.float_value);
    jyt_value_release(f);
    return;
  }
  if (!strcmp(op, "ladd") || !strcmp(op, "lsub") || !strcmp(op, "lmul")) {
    /* The boxed entries compiled code calls: operands borrowed, result in a fresh box. */
    JytValue *box = op[1] == 0x61 ? jyt_llvm_add_value(&x, &y) : op[1] == 0x73 ? jyt_llvm_sub_value(&x, &y) : jyt_llvm_mul_value(&x, &y);
    answer(jyt_value_clone(*box));
    jyt_value_release(x);
    jyt_value_release(y);
    return;
  }
  if (!strcmp(op, "add")) answer(jyt_add(x, y));
  else if (!strcmp(op, "sub")) answer(jyt_sub(x, y));
  else if (!strcmp(op, "mul")) answer(jyt_mul(x, y));
  else if (!strcmp(op, "div")) answer(jyt_div_op(x, y));
  else if (!strcmp(op, "mod")) answer(jyt_mod(x, y));
  else if (!strcmp(op, "pow")) answer(jyt_int_pow_any(x, y));
  else if (!strcmp(op, "and")) answer(jyt_bitwise_and(x, y));
  else if (!strcmp(op, "or")) answer(jyt_bitwise_or(x, y));
  else if (!strcmp(op, "xor")) answer(jyt_bitwise_xor(x, y));
  else if (!strcmp(op, "shl")) answer(jyt_shift_left(x, y));
  else if (!strcmp(op, "shr")) answer(jyt_shift_right(x, y));
  else if (!strcmp(op, "cmp")) {
    int lt = hey_truthy_release(hey_lt(jyt_value_clone(x), jyt_value_clone(y)));
    int eq = hey_truthy_release(jyt_eq(jyt_value_clone(x), jyt_value_clone(y)));
    printf("%d small\n", eq ? 0 : lt ? -1 : 1);
    jyt_value_release(x);
    jyt_value_release(y);
  } else {
    printf("bad-op %s\n", op);
    exit(2);
  }
}

int main(void) {
  jyt_runtime_init();
  jyt_runtime_error_silence_push();
  char line[1 << 16];
  char op[16], a[30000], b[30000];
  while (fgets(line, sizeof(line), stdin)) {
    b[0] = '\0';
    if (sscanf(line, "%15s %29999s %29999s", op, a, b) < 2) continue;
    int text_op = is_text_op(op);
    JytValue x = text_op ? text_arg(a) : parse(a);
    JytValue y = b[0] ? (text_op ? text_arg(b) : parse(b)) : jyt_int(0);
    /* A runtime error ends this one case (fail fast, isolated), as it ends a unit of work. */
    JytRuntimeRecovery recovery;
    jyt_runtime_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      jyt_runtime_recovery_pop(&recovery, 1);
      jyt_runtime_clear_error();
      printf("error\n");
      continue;
    }
    run_case(op, x, y);
    jyt_runtime_recovery_pop(&recovery, 0);
  }
  return 0;
}
