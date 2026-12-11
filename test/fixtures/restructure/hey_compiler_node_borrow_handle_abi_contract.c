#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hey_compiler_nodes.h"

static void require_true(int condition, const char *message) {
  if (condition) return;
  fprintf(stderr, "compiler-node borrow-handle ABI failed: %s\n", message);
  exit(1);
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

static HeyValue borrow_expr(HeyValue node) {
  return hey_compiler_node_read_index_borrowed_builtin(
    hey_value_clone(node),
    hey_int(18)
  );
}

int main(void) {
  HeyValue node;
  HeyValue borrow;
  HeyValue alias;
  HeyValue owned;
  HeyValue stale;
  HeyValue object;
  HeyValue array;
  HeyValue present;
  HeyValue first;
  HeyValue callable;
  HeyValue rejected;
  char *rendered;

  hey_runtime_init();
  hey_runtime_set_count_errors(1);
  hey_runtime_error_silence_push();
  node = make_expr();

  borrow = borrow_expr(node);
  require_true(hey_value_is_compiler_node_borrow(borrow), "begin returns a language-visible borrow handle");
  alias = hey_value_clone(borrow);
  owned = hey_compiler_node_borrow_to_owned_builtin(hey_value_clone(borrow));
  require_true(owned.kind == HEY_STRING && hey_string_value_compare_cstr(&owned, "ready") == 0,
               "explicit promotion clones the borrowed field value");
  hey_compiler_node_borrow_end_builtin(borrow);
  stale = hey_compiler_node_borrow_to_owned_builtin(alias);
  require_true(stale.kind == HEY_NIL, "ending one token invalidates every copied token");
  hey_value_release(stale);
  hey_value_release(node);
  require_true(owned.kind == HEY_STRING && hey_string_value_compare_cstr(&owned, "ready") == 0,
               "promoted value survives owner release");
  hey_value_release(owned);

  node = make_expr();
  object = hey_json_empty_object();
  object = hey_json_put_key(object, "borrow", borrow_expr(node));
  present = hey_json_has_key(hey_value_clone(object), "borrow");
  require_true(present.kind == HEY_BOOL && !present.as.bool_value,
               "object storage rejects a borrow handle");
  hey_value_release(present);
  hey_value_release(object);

  array = hey_json_empty_array();
  array = hey_json_push(array, borrow_expr(node));
  first = hey_json_get(hey_value_clone(array), hey_int(0));
  require_true(first.kind == HEY_NIL, "array storage rejects a borrow handle");
  hey_value_release(first);
  hey_value_release(array);

  borrow = borrow_expr(node);
  rendered = hey_value_to_owned_cstr(borrow);
  require_true(strcmp(rendered, "#<compiler-node-borrow>") == 0,
               "rendering fails closed without exposing the borrowed value");
  free(rendered);
  hey_value_release(borrow);

  callable = hey_callable_named("contract", 1);
  rejected = hey_callable_bind(callable, borrow_expr(node));
  require_true(rejected.kind == HEY_NIL, "callable capture rejects a borrow handle");
  hey_value_release(rejected);

  rejected = hey_compiler_node_borrow_escape_guard(borrow_expr(node), "return");
  require_true(rejected.kind == HEY_NIL, "return boundary rejects a borrow handle");
  hey_value_release(rejected);

  hey_value_release(node);

  printf("ordinary_handle_created=true\n");
  printf("explicit_promotion_survives_owner_release=true\n");
  printf("copied_tokens_invalidate_together=true\n");
  printf("object_storage_rejected=true\n");
  printf("array_storage_rejected=true\n");
  printf("serialization_rejected=true\n");
  printf("callable_capture_rejected=true\n");
  printf("return_escape_rejected=true\n");

  hey_runtime_error_silence_pop();
  hey_runtime_set_count_errors(0);
  hey_runtime_clear_error();
  hey_runtime_shutdown();
  return 0;
}
