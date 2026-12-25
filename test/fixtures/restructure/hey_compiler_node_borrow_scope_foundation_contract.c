#include <stdio.h>
#include <stdlib.h>

#include "hey_compiler_nodes.h"

#define READS 1000

static void require_true(int condition, const char *message) {
  if (condition) return;
  fprintf(stderr, "compiler-node borrow-scope foundation failed: %s\n", message);
  exit(1);
}

static long stat_value(HeyValue stats, const char *key) {
  HeyValue value = hey_json_get_key(hey_value_clone(stats), key);
  long result = value.kind == HEY_INT ? value.as.int_value : -1;
  hey_value_release(value);
  return result;
}

static void snapshot(long *clones, long *strdups, long *xmalloc_calls) {
  HeyValue stats = hey_allocations_value();
  *clones = stat_value(stats, "clones");
  *strdups = stat_value(stats, "strdup_calls");
  *xmalloc_calls = stat_value(stats, "xmalloc_calls");
  hey_value_release(stats);
}

static HeyValue make_expr(void) {
  HeyValue fields[4] = {
    hey_string("sample.hey"),
    hey_int(7),
    hey_string("ready"),
    hey_string("ready")
  };
  return hey_compiler_node_make_builtin(
    hey_string("expr"),
    hey_json_array_new_values(4, fields)
  );
}

int main(void) {
  HeyValue node;
  HeyValue owned;
  HeyCompilerNodeBorrow borrow;
  HeyCompilerNodeBorrow nested;
  long baseline_clones;
  long baseline_strdups;
  long baseline_xmalloc_calls;
  long scope_clones;
  long scope_strdups;
  long scope_xmalloc_calls;
  int index;

  hey_runtime_init();
  node = make_expr();

  {
    HeyValue not_node = hey_int(3);
    require_true(!hey_compiler_node_borrow_begin(&not_node, 8, &borrow), "non-node owner is rejected");
    require_true(hey_compiler_node_borrow_value(&borrow) == NULL, "failed begin leaves scope inactive");
    require_true(!hey_compiler_node_borrow_begin(&node, 999, &borrow), "unknown field id is rejected");
    require_true(hey_compiler_node_borrow_value(&borrow) == NULL, "invalid field leaves scope inactive");
  }

  require_true(hey_compiler_node_borrow_begin(&node, 8, &borrow), "first nested scope begins");
  require_true(hey_compiler_node_borrow_begin(&node, 8, &nested), "second nested scope begins");
  hey_compiler_node_borrow_end(&borrow);
  require_true(hey_compiler_node_borrow_value(&nested) != NULL, "ending one scope does not invalidate another");
  hey_compiler_node_borrow_end(&nested);
  hey_compiler_node_borrow_end(&nested);
  require_true(hey_compiler_node_borrow_value(&nested) == NULL, "scope end is idempotent");

  hey_allocations_reset();
  snapshot(&baseline_clones, &baseline_strdups, &baseline_xmalloc_calls);

  hey_allocations_reset();
  for (index = 0; index < READS; index += 1) {
    const HeyValue *value;
    require_true(hey_compiler_node_borrow_begin(&node, 8, &borrow), "begin accepts a live exact-node owner");
    value = hey_compiler_node_borrow_value(&borrow);
    require_true(value && value->kind == HEY_INT && value->as.int_value == 7, "borrow exposes the physical slot while active");
    hey_compiler_node_borrow_end(&borrow);
    require_true(hey_compiler_node_borrow_value(&borrow) == NULL, "ended borrow cannot be read");
  }
  snapshot(&scope_clones, &scope_strdups, &scope_xmalloc_calls);
  require_true(scope_clones - baseline_clones == 0, "begin/read/end performs no value clones");
  require_true(scope_strdups - baseline_strdups == 0, "begin/read/end duplicates no strings");
  require_true(scope_xmalloc_calls - baseline_xmalloc_calls == 0, "begin/read/end performs no heap allocations");

  require_true(hey_compiler_node_borrow_begin(&node, 8, &borrow), "promotion borrow begins");
  owned = hey_compiler_node_borrow_to_owned(&borrow);
  hey_compiler_node_borrow_end(&borrow);
  hey_value_release(node);
  require_true(owned.kind == HEY_INT && owned.as.int_value == 7, "explicit promotion survives owner release");
  hey_value_release(owned);

  printf("reads=%d\n", READS);
  printf("scope_added_clones=%ld\n", scope_clones - baseline_clones);
  printf("scope_added_strdups=%ld\n", scope_strdups - baseline_strdups);
  printf("scope_added_heap_allocations=%ld\n", scope_xmalloc_calls - baseline_xmalloc_calls);
  printf("ended_read_rejected=true\n");
  printf("invalid_begin_rejected=true\n");
  printf("nested_scopes_independent=true\n");
  printf("scope_end_idempotent=true\n");
  printf("explicit_promotion_survives_owner_release=true\n");

  hey_runtime_shutdown();
  return 0;
}
