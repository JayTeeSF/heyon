/* Big-integer runtime cases (L-LAN-30 big-integer runtime design), driven
 * by test/check_hey_bigint.rb, which feeds one operation per line on stdin and compares every answer with Ruby's
 * Integer. A line is `op a b`; the answer line is `<decimal> <form>`, where form is small (HEY_INT) or big
 * (HEY_BIGINT), or `error` when the runtime reported an error. Every result is also checked against the
 * canonical invariant, and printed through the same text paths a program uses (to_s and JSON). */
#define _POSIX_C_SOURCE 200809L
#include "hey_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HeyValue parse(const char *text) {
  HeyValue v;
  if (!hey_bigint_parse_decimal(text, strlen(text), &v)) {
    printf("bad-input %s\n", text);
    exit(2);
  }
  return v;
}

static void answer(HeyValue v) {
  if (hey_runtime_error_count()) {
    printf("error\n");
    hey_runtime_clear_error();
    hey_value_release(v);
    return;
  }
  if (!hey_int_is_canonical(v)) {
    printf("NONCANONICAL\n");
    hey_value_release(v);
    return;
  }
  char *text = hey_value_to_owned_cstr(v);
  HeyValue json = hey_json_stringify(hey_value_clone(v));
  const char *json_text = json.kind == HEY_STRING ? json.as.str.data : "?";
  if (strcmp(text, json_text) != 0) printf("JSON-DIFFERS %s %s\n", text, json_text);
  printf("%s %s\n", text, v.kind == HEY_BIGINT ? "big" : "small");
  free(text);
  hey_value_release(json);
  hey_value_release(v);
}

/* Text operands travel hex-encoded (`-` is the empty text) so any byte, space or NUL can be tested. */
static HeyValue text_arg(const char *hex) {
  char bytes[15000];
  size_t n = 0;
  if (strcmp(hex, "-") != 0) {
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
      unsigned v = 0;
      sscanf(hex + i, "%2x", &v);
      bytes[n++] = (char)v;
    }
  }
  return hey_string_from_range(bytes, n);
}

static int is_text_op(const char *op) {
  return !strcmp(op, "toi") || !strcmp(op, "tofs") || !strcmp(op, "iparse") || !strcmp(op, "fparse") || !strcmp(op, "fmul") || !strcmp(op, "fdiv") || !strcmp(op, "jsonrt");
}

static void float_answer(HeyValue f) {
  if (f.kind == HEY_NIL) printf("nil\n");
  else if (f.kind == HEY_FLOAT) printf("%.17g float\n", f.as.float_value);
  else answer(f);
}

static void run_case(const char *op, HeyValue x, HeyValue y) {
  if (!strcmp(op, "jsonrt")) {
    HeyValue text = hey_json_stringify(hey_json_parse(x));
    printf("%s text\n", text.as.str.data);
    hey_value_release(text);
    hey_value_release(y);
    return;
  }
  if (!strcmp(op, "toi")) { answer(hey_to_i_builtin(x)); return; }
  if (!strcmp(op, "iparse")) { HeyValue v = hey_int_parse_builtin(x); if (v.kind == HEY_NIL) printf("nil\n"); else answer(v); return; }
  if (!strcmp(op, "tofs")) { float_answer(hey_to_f_builtin(x)); return; }
  if (!strcmp(op, "fparse")) { float_answer(hey_float_parse_builtin(x)); return; }
  if (!strcmp(op, "fmul")) { float_answer(hey_mul(hey_to_f_builtin(x), hey_to_f_builtin(y))); return; }
  if (!strcmp(op, "fdiv")) { float_answer(hey_div_op(hey_to_f_builtin(x), hey_to_f_builtin(y))); return; }
  if (!strcmp(op, "neg")) { answer(hey_neg(x)); return; }
  if (!strcmp(op, "parse")) { answer(x); return; }
  if (!strcmp(op, "tof")) {
    HeyValue f = hey_to_f_builtin(x);
    if (hey_runtime_error_count()) { hey_runtime_clear_error(); printf("error\n"); }
    else printf("%.17g float\n", f.as.float_value);
    hey_value_release(f);
    return;
  }
  if (!strcmp(op, "ladd") || !strcmp(op, "lsub") || !strcmp(op, "lmul")) {
    /* The boxed entries compiled code calls: operands borrowed, result in a fresh box. */
    HeyValue *box = op[1] == 0x61 ? hey_llvm_add_value(&x, &y) : op[1] == 0x73 ? hey_llvm_sub_value(&x, &y) : hey_llvm_mul_value(&x, &y);
    answer(hey_value_clone(*box));
    hey_value_release(x);
    hey_value_release(y);
    return;
  }
  if (!strcmp(op, "add")) answer(hey_add(x, y));
  else if (!strcmp(op, "sub")) answer(hey_sub(x, y));
  else if (!strcmp(op, "mul")) answer(hey_mul(x, y));
  else if (!strcmp(op, "div")) answer(hey_div_op(x, y));
  else if (!strcmp(op, "mod")) answer(hey_mod(x, y));
  else if (!strcmp(op, "pow")) answer(hey_int_pow_any(x, y));
  else if (!strcmp(op, "and")) answer(hey_bitwise_and(x, y));
  else if (!strcmp(op, "or")) answer(hey_bitwise_or(x, y));
  else if (!strcmp(op, "xor")) answer(hey_bitwise_xor(x, y));
  else if (!strcmp(op, "shl")) answer(hey_shift_left(x, y));
  else if (!strcmp(op, "shr")) answer(hey_shift_right(x, y));
  else if (!strcmp(op, "cmp")) {
    int lt = hey_truthy_release(hey_lt(hey_value_clone(x), hey_value_clone(y)));
    int eq = hey_truthy_release(hey_eq(hey_value_clone(x), hey_value_clone(y)));
    printf("%d small\n", eq ? 0 : lt ? -1 : 1);
    hey_value_release(x);
    hey_value_release(y);
  } else {
    printf("bad-op %s\n", op);
    exit(2);
  }
}

int main(void) {
  hey_runtime_init();
  hey_runtime_error_silence_push();
  char line[1 << 16];
  char op[16], a[30000], b[30000];
  while (fgets(line, sizeof(line), stdin)) {
    b[0] = '\0';
    if (sscanf(line, "%15s %29999s %29999s", op, a, b) < 2) continue;
    int text_op = is_text_op(op);
    HeyValue x = text_op ? text_arg(a) : parse(a);
    HeyValue y = b[0] ? (text_op ? text_arg(b) : parse(b)) : hey_int(0);
    /* A runtime error ends this one case (fail fast, isolated), as it ends a unit of work. */
    HeyRuntimeRecovery recovery;
    hey_runtime_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      hey_runtime_recovery_pop(&recovery, 1);
      hey_runtime_clear_error();
      printf("error\n");
      continue;
    }
    run_case(op, x, y);
    hey_runtime_recovery_pop(&recovery, 0);
  }
  return 0;
}
