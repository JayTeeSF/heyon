#include "hey_runtime.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exact boxed-pointer signatures declared in the saved final provider MIR. */
extern HeyValue *hey_fn_Math__sqrt(HeyValue *);
extern HeyValue *hey_fn_Math__exp(HeyValue *);
extern HeyValue *hey_fn_Math__log(HeyValue *);
extern HeyValue *hey_fn_Math__pow(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Math__floor(HeyValue *);

static HeyValue argument(const char *text, int integer) {
  if (!integer) return hey_float(strtod(text, NULL));
  char *end = NULL;
  errno = 0;
  long value = strtol(text, &end, 10);
  if (errno || !end || *end) abort();
  return hey_int(value);
}

int main(int argc, char **argv) {
  if (argc < 3) return 64;
  hey_runtime_init();
  int repl_f64 = !strcmp(argv[1], "repl-f64-failure");
  int repl_ptr = !strcmp(argv[1], "repl-pointer-failure");
  int integer_first = !strncmp(argv[1], "integer-", 8);
  const char *operation = integer_first ? argv[1] + 8 : argv[1];
  if (repl_f64) operation = "exp";
  if (repl_ptr) operation = "sqrt";
  int int_power = !strcmp(operation, "int-pow");
  HeyValue x = argument(argv[2], integer_first);
  HeyValue y = argc > 3 ? argument(argv[3], int_power) : hey_nil();
  if (!strcmp(operation, "bad-type") || repl_f64) x = hey_string("4");
  HeyValue before_x = x, before_y = y;
  if (repl_f64 || repl_ptr) hey_runtime_set_count_errors(1);
  HeyValue *result = NULL;
  if (!strcmp(operation, "sqrt") || !strcmp(operation, "bad-type")) result = hey_fn_Math__sqrt(&x);
  if (!strcmp(operation, "exp")) result = hey_fn_Math__exp(&x);
  if (!strcmp(operation, "log")) result = hey_fn_Math__log(&x);
  if (!strcmp(operation, "floor")) result = hey_fn_Math__floor(&x);
  if (!strcmp(operation, "pow") || int_power) result = hey_fn_Math__pow(&x, &y);
  if (memcmp(&x, &before_x, sizeof(x)) || memcmp(&y, &before_y, sizeof(y))) return 66;
  if (repl_f64) {
    if (hey_runtime_error_count() != 1 || !result || result->kind != HEY_FLOAT || result->as.float_value != 1.0) return 67;
    puts("repl-return=f64 errors=1 continuation=exp-zero");
  } else if (repl_ptr) {
    if (hey_runtime_error_count() != 1 || result != NULL) return 68;
    puts("repl-return=ptr errors=1 continuation=null");
  } else {
    if (!result || result->kind != HEY_FLOAT) return 65;
    printf("%.17g\n", result->as.float_value);
  }
  hey_llvm_release_value_ptr(result);
  hey_value_release(x);
  hey_value_release(y);
  hey_runtime_shutdown();
  return 0;
}
