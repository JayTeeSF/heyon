#include <stdio.h>
#include <stdlib.h>

#include "hey_compiler_nodes.h"
#include "hey_node_compatibility.h"

#define READS 1000

static void require_true(int condition, const char *message) {
  if (condition) return;
  fprintf(stderr, "indexed compiler node read contract failed: %s\n", message);
  exit(1);
}

static long stat_value(HeyValue stats, const char *key) {
  HeyValue value = hey_json_get_key(hey_value_clone(stats), key);
  long result = value.kind == HEY_INT ? value.as.int_value : -1;
  hey_value_release(value);
  return result;
}

static void snapshot(long *clones, long *strdups) {
  HeyValue stats = hey_allocations_value();
  *clones = stat_value(stats, "clones");
  *strdups = stat_value(stats, "strdup_calls");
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
  const HeyValue *physical_line;
  long baseline_clones;
  long baseline_strdups;
  long borrow_clones;
  long borrow_strdups;
  long indexed_clones;
  long indexed_strdups;
  long named_clones;
  long named_strdups;
  int index;

  hey_runtime_init();
  node = make_expr();

  require_true(hey_compiler_node_logical_field_id_cstr("kind") == 0, "kind field id is stable");
  require_true(hey_compiler_node_logical_field_id_cstr("else_body") == 20, "else_body field id is stable");
  require_true(hey_compiler_node_logical_field_id_cstr("missing") == -1, "unknown fields have no id");
  physical_line = hey_node_field_borrow(hey_node_from_value_borrow(&node), 2);
  require_true(physical_line != NULL, "expr physical line slot exists");

  hey_allocations_reset();
  snapshot(&baseline_clones, &baseline_strdups);

  hey_allocations_reset();
  for (index = 0; index < READS; index += 1) {
    const HeyValue *borrowed = hey_compiler_node_read_index_borrow(&node, 8);
    require_true(borrowed == physical_line, "direct indexed borrow returns the physical slot");
    require_true(borrowed->kind == HEY_INT && borrowed->as.int_value == 7, "borrowed line value is correct");
  }
  snapshot(&borrow_clones, &borrow_strdups);

  hey_allocations_reset();
  for (index = 0; index < READS; index += 1) {
    HeyValue value = hey_compiler_node_read_index_builtin(hey_value_clone(node), hey_int(8));
    require_true(value.kind == HEY_INT && value.as.int_value == 7, "owned indexed read is correct");
    hey_value_release(value);
  }
  snapshot(&indexed_clones, &indexed_strdups);

  hey_allocations_reset();
  for (index = 0; index < READS; index += 1) {
    HeyValue value = hey_compiler_node_read_builtin(hey_value_clone(node), hey_string("line"));
    require_true(value.kind == HEY_INT && value.as.int_value == 7, "owned named read is correct");
    hey_value_release(value);
  }
  snapshot(&named_clones, &named_strdups);

  printf("reads=%d\n", READS);
  printf("borrow_added_clones=%ld\n", borrow_clones - baseline_clones);
  printf("borrow_added_strdups=%ld\n", borrow_strdups - baseline_strdups);
  printf("indexed_owned_added_clones=%ld\n", indexed_clones - baseline_clones);
  printf("indexed_owned_added_strdups=%ld\n", indexed_strdups - baseline_strdups);
  printf("named_owned_added_clones=%ld\n", named_clones - baseline_clones);
  printf("named_owned_added_strdups=%ld\n", named_strdups - baseline_strdups);

  hey_value_release(node);
  hey_runtime_shutdown();
  return 0;
}
