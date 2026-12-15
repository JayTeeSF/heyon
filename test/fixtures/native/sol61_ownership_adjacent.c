/* Reuse the exact native observers and protected caller inputs from the
 * primary regression. Providers transfer distinct owned carriers. */
#include "sol61_ownership_borrowing_operand.c"
HeyValue *sol61_ownership_node_provider(void) {
  return track_box(reader_boxes,hey_llvm_value_clone_ptr(borrowed[0]),&reader_made);
}
HeyValue *sol61_ownership_field_provider(void) {
  return sol61_ownership_int(1);
}
