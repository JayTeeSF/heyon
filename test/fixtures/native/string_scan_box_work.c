#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long long boxed_bytes;
static unsigned long long boxed_calls;
static void report_boxing(void) {
  fprintf(stderr, "STRING_BOX_WORK calls=%llu bytes=%llu\n", boxed_calls, boxed_bytes);
}
/* The report is registered before main, so a scan that boxes nothing reports zero work. */
__attribute__((constructor)) static void register_report(void) { atexit(report_boxing); }
/* Only these symbols are substituted in the emitted fixture. The actual runtime
   constructors still execute; input bytes measure real boxing work. */
HeyValue *hey_test_counted_string_value(HeySds value) {
  boxed_calls++;
  boxed_bytes += value.data ? hey_string_length(value) : 0;
  return hey_llvm_string_value(value);
}
HeyValue *hey_test_counted_string_value_sds(HeySds value) {
  boxed_calls++;
  boxed_bytes += value.data ? hey_string_length(value) : 0;
  return hey_llvm_string_value_sds(value);
}
