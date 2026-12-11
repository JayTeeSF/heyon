/* Execute the existing MIR property-tail fixture against actual runtime views.
 * This observer refuses any release of the caller's root/interior pointers;
 * only the per-frame scratch boxes belong to the generated callee. */
#include "hey_runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
extern int64_t scalar_tail_property(HeyValue *, int64_t);
extern void hey_test_real_release_value_ptr(HeyValue *);
static HeyValue *borrowed[9];
static unsigned long retired;
void hey_llvm_release_value_ptr(HeyValue *value) {
  for (size_t i = 0; i < sizeof(borrowed) / sizeof(borrowed[0]); ++i) {
    if (value && value == borrowed[i]) {
      fputs("borrowed-property-release\n", stderr);
      exit(91);
    }
  }
  if (value) retired++;
  hey_test_real_release_value_ptr(value);
}
int main(void) {
  hey_runtime_init();
  borrowed[0] = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"next\":{\"next\":{\"next\":{\"next\":{\"next\":{\"next\":{\"next\":{\"next\":null}}}}}}}}"));
  for (int i = 1; i <= 8; ++i)
    borrowed[i] = hey_llvm_json_plain_property_borrowed_value(borrowed[i - 1], "next");
  if (scalar_tail_property(borrowed[0], 8) != 0 || retired != 8) {
    fprintf(stderr, "property-frame-cleanup result/retired=%lu\n", retired);
    return 1;
  }
  /* The original root and first field must still be usable after all frames. */
  if (borrowed[0]->kind != HEY_JSON || borrowed[1]->kind != HEY_JSON ||
      scalar_tail_property(borrowed[0], 1) != 0 || retired != 9) return 2;
  hey_test_real_release_value_ptr(borrowed[0]);
  hey_runtime_shutdown();
  puts("scalar-tail-property=PASS interior-preserved frame-cleanup=9");
  return 0;
}
