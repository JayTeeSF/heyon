#include "jyt_runtime.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exact boxed-pointer signatures declared in the saved final provider MIR. */
extern JytValue *hey_fn_Math__sqrt(JytValue *);
extern JytValue *hey_fn_Math__exp(JytValue *);
extern JytValue *hey_fn_Math__log(JytValue *);
extern JytValue *hey_fn_Math__pow(JytValue *, JytValue *);
extern JytValue *hey_fn_Math__floor(JytValue *);

static JytValue argument(const char *text, int integer) {
  if (!integer) return jyt_float(strtod(text, NULL));
  char *end = NULL;
  errno = 0;
  long value = strtol(text, &end, 10);
  if (errno || !end || *end) abort();
  return jyt_int(value);
}

int main(int argc, char **argv) {
  if (argc < 3) return 64;
  jyt_runtime_init();
  int repl_f64 = !strcmp(argv[1], "repl-f64-failure");
  int repl_ptr = !strcmp(argv[1], "repl-pointer-failure");
  int integer_first = !strncmp(argv[1], "integer-", 8);
  const char *operation = integer_first ? argv[1] + 8 : argv[1];
  if (repl_f64) operation = "exp";
  if (repl_ptr) operation = "sqrt";
  int int_power = !strcmp(operation, "int-pow");
  JytValue x = argument(argv[2], integer_first);
  JytValue y = argc > 3 ? argument(argv[3], int_power) : jyt_nil();
  if (!strcmp(operation, "bad-type") || repl_f64) x = jyt_string("4");
  JytValue before_x = x, before_y = y;
  if (repl_f64 || repl_ptr) hey_runtime_set_count_errors(1);
  JytValue *result = NULL;
  if (!strcmp(operation, "sqrt") || !strcmp(operation, "bad-type")) result = hey_fn_Math__sqrt(&x);
  if (!strcmp(operation, "exp")) result = hey_fn_Math__exp(&x);
  if (!strcmp(operation, "log")) result = hey_fn_Math__log(&x);
  if (!strcmp(operation, "floor")) result = hey_fn_Math__floor(&x);
  if (!strcmp(operation, "pow") || int_power) result = hey_fn_Math__pow(&x, &y);
  if (memcmp(&x, &before_x, sizeof(x)) || memcmp(&y, &before_y, sizeof(y))) return 66;
  if (repl_f64) {
    if (jyt_runtime_error_count() != 1 || !result || result->kind != JYT_FLOAT || result->as.float_value != 1.0) return 67;
    puts("repl-return=f64 errors=1 continuation=exp-zero");
  } else if (repl_ptr) {
    if (jyt_runtime_error_count() != 1 || result != NULL) return 68;
    puts("repl-return=ptr errors=1 continuation=null");
  } else {
    if (!result || result->kind != JYT_FLOAT) return 65;
    printf("%.17g\n", result->as.float_value);
  }
  jyt_llvm_release_value_ptr(result);
  jyt_value_release(x);
  jyt_value_release(y);
  jyt_runtime_shutdown();
  return 0;
}
