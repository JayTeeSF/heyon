#include <stdio.h>
#include <stdlib.h>

#include "jyt_runtime.h"
#include "jyt_runtime_internal.h"

/*
 * These focused contracts exercise runtime-backed node builder/generated-node
 * behavior without parser transport. Darwin resolves the runtime object's
 * optional parser bridge as a normal undefined symbol after the public header's
 * earlier declaration, so provide a test-only fail-closed definition. If a
 * contract unexpectedly crosses the parser transport boundary, abort loudly.
 */
JytValue hey_compiler_node_from_legacy_builtin(JytValue legacy) {
  jyt_value_release(legacy);
  fputs("agent00 test-only compiler-node bridge was called unexpectedly\n", stderr);
  abort();
}

/*
 * The exact-node introspection boundary (hey_compiler_node_find_logical_pair in
 * runtime/hey_runtime.c) reaches the generated layer through these two, and it
 * is the ONLY thing in the runtime that does.
 *
 * WEAK, because the contracts that share this stub link different subsets:
 * agent00's links neither the generated compatibility layer nor
 * runtime/hey_compiler_nodes.c and needs both definitions, while the
 * generated-node compatibility contract links the real
 * hey_generated_node_pair_for_field_id and must keep it. A weak stub yields to
 * a real definition and supplies one only where none exists.
 *
 * Both are unreachable in these contracts: the boundary returns before calling
 * either unless the receiver is an exact node, and no exact node can exist
 * where the generated layer is absent. Reaching one means an ordinary object
 * crossed the boundary -- precisely the regression the ruling exists to
 * prevent -- so abort loudly rather than answer.
 */
__attribute__((weak)) long hey_compiler_node_logical_field_id_cstr(const char *field) {
  (void)field;
  fputs("agent00 test-only exact-node introspection registry was called unexpectedly\n", stderr);
  abort();
}

__attribute__((weak)) JytJsonPair *hey_generated_node_pair_for_field_id(JytJsonObject *object, long field_id) {
  (void)object;
  (void)field_id;
  fputs("agent00 test-only exact-node introspection dispatch was called unexpectedly\n", stderr);
  abort();
}
