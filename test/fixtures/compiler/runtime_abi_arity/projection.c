#include <assert.h>
#include <string.h>
#include "hey_runtime_callables.inc"
/* One binding per arity: every two-form conversion is two single-arity internal bindings, each with exactly
 * one ABI shape whose single-ABI fields name it, and no runtime row stands for the Hey function itself. */
static void single(const HeyRuntimeCallableEntry *entry, long arity, const char *symbol, const char *argument_kinds) {
  assert(entry->arity == arity && entry->llvm_abi_count == 1 && entry->llvm_arity == arity);
  assert(strcmp(entry->llvm_symbol, symbol) == 0 && strcmp(entry->llvm_abis[0].symbol, symbol) == 0);
  assert(strcmp(entry->llvm_abis[0].argument_kinds, argument_kinds) == 0);
  assert(strcmp(entry->llvm_abis[0].argument_ownership, "borrow") == 0);
}
int main(void) {
  int seen = 0, fixed_seen = 0;
  for (unsigned long i = 0; i < HEY_RUNTIME_CALLABLE_TABLE_COUNT; ++i) {
    const HeyRuntimeCallableEntry *entry = &hey_runtime_callable_table[i];
    const char *identity = entry->identity;
    assert(strcmp(identity, "bytes") && strcmp(identity, "text") && strcmp(identity, "to_i") && strcmp(identity, "Int"));
    if (strcmp(identity, "HeyRuntimeBindings.bytes_value") == 0) { seen++; single(entry, 1, "hey_llvm_bytes_value", "boxed"); }
    if (strcmp(identity, "HeyRuntimeBindings.bytes_encoded") == 0) { seen++; single(entry, 2, "hey_llvm_bytes_encoding_value", "boxed,boxed"); }
    if (strcmp(identity, "HeyRuntimeBindings.to_i_value") == 0) { seen++; single(entry, 1, "hey_llvm_value_to_i64", "boxed"); }
    if (strcmp(identity, "HeyRuntimeBindings.to_i_base") == 0) { seen++; single(entry, 2, "hey_llvm_value_to_i_boxed_base64", "boxed,boxed"); }
    if (strcmp(identity, "basename") == 0) {
      fixed_seen++;
      assert(entry->llvm_abi_count == 1 && entry->llvm_arity == 1);
      assert(strcmp(entry->llvm_symbol, entry->llvm_abis[0].symbol) == 0);
    }
  }
  assert(seen == 4 && fixed_seen == 1);
  return 0;
}
