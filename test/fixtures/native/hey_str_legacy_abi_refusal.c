/* The legacy C MIR consumer uses this exact generated table. A value-String
 * profile must not be exposed through its pointer-only ABI projection. */
#include <string.h>
#include <stdio.h>
#include "hey_runtime_callables.inc"
int main(void) {
  const long ids[] = {1357322880,1677342575,465599220,214233758,519485081,
                      349485035,1124745776,2097962506,2122236815};
  unsigned found=0;
  for (unsigned k=0;k<sizeof ids/sizeof ids[0];++k) {
    for (unsigned i=0;i<HEY_RUNTIME_CALLABLE_TABLE_COUNT;++i) {
      const HeyRuntimeCallableEntry *entry=&hey_runtime_callable_table[i];
      if(entry->target_id!=ids[k]) continue;
      ++found;
      if(entry->llvm_abi_count!=0 || entry->llvm_abis!=0 || entry->llvm_symbol[0]!='\0') {
        fprintf(stderr,"legacy consumer exposed value-String ABI %ld\n",entry->target_id);return 1;
      }
    }
  }
  if(found!=sizeof ids/sizeof ids[0]) return 2;
  puts("legacy value-String ABI refusal metadata: PASS");return 0;
}
