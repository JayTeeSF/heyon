#include "hey_runtime.h"
#include <stdio.h>
extern long property_argument(HeyValue *, long);
int main(void) {
  hey_runtime_init();
  HeySds inputs[] = {HEY_SDS_ARG("{\"size\":17}"), HEY_SDS_ARG("{\"a\":1,\"b\":2}"), HEY_SDS_ARG("[1,2,3]")};
  long expected[] = {17,2,3};
  for (long n=0; n<1000; ++n) {
    HeyValue *record=hey_llvm_json_parse_cstr(inputs[n%3]);
    if (property_argument(record,n) != n+1+expected[n%3]) return 11;
    if (property_argument(record,n) != n+1+expected[n%3]) return 12;
    hey_llvm_release_value_ptr(record);
  }
  hey_runtime_shutdown();
  puts("property-runtime-identity=PASS iterations=1000 own-key-and-fallback");
  return 0;
}
