#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hey_compiler_nodes.h"

static void require_true(int condition, const char *message) {
  if (condition) return;
  fprintf(stderr, "compiler-node borrow-handle ABI failed: %s\n", message);
  exit(1);
}

static JytValue make_expr(void) {
  JytValue fields[4] = {
    jyt_string("sample.jyt"),
    jyt_int(7),
    jyt_string("ready"),
    jyt_string("ready")
  };
  return hey_compiler_node_make_builtin(
    jyt_string("expr"),
    jyt_json_array_new_values(4, fields)
  );
}

static JytValue borrow_expr(JytValue node) {
  return hey_compiler_node_read_index_borrowed_builtin(
    jyt_value_clone(node),
    jyt_int(18)
  );
}

int main(void) {
  JytValue node;
  JytValue borrow;
  JytValue alias;
  JytValue owned;
  JytValue stale;
  JytValue object;
  JytValue array;
  JytValue present;
  JytValue first;
  JytValue callable;
  JytValue rejected;
  char *rendered;

  jyt_runtime_init();
  hey_runtime_set_count_errors(1);
  jyt_runtime_error_silence_push();
  node = make_expr();

  borrow = borrow_expr(node);
  require_true(hey_value_is_compiler_node_borrow(borrow), "begin returns a language-visible borrow handle");
  alias = jyt_value_clone(borrow);
  owned = hey_compiler_node_borrow_to_owned_builtin(jyt_value_clone(borrow));
  require_true(owned.kind == JYT_STRING && jyt_string_value_compare_cstr(&owned, "ready") == 0,
               "explicit promotion clones the borrowed field value");
  hey_compiler_node_borrow_end_builtin(borrow);
  stale = hey_compiler_node_borrow_to_owned_builtin(alias);
  require_true(stale.kind == JYT_NIL, "ending one token invalidates every copied token");
  jyt_value_release(stale);
  jyt_value_release(node);
  require_true(owned.kind == JYT_STRING && jyt_string_value_compare_cstr(&owned, "ready") == 0,
               "promoted value survives owner release");
  jyt_value_release(owned);

  node = make_expr();
  object = jyt_json_empty_object();
  object = jyt_json_put_key(object, "borrow", borrow_expr(node));
  present = hey_json_has_key(jyt_value_clone(object), "borrow");
  require_true(present.kind == JYT_BOOL && !present.as.bool_value,
               "object storage rejects a borrow handle");
  jyt_value_release(present);
  jyt_value_release(object);

  array = jyt_json_empty_array();
  array = jyt_json_push(array, borrow_expr(node));
  first = jyt_json_get(jyt_value_clone(array), jyt_int(0));
  require_true(first.kind == JYT_NIL, "array storage rejects a borrow handle");
  jyt_value_release(first);
  jyt_value_release(array);

  borrow = borrow_expr(node);
  rendered = jyt_value_to_owned_cstr(borrow);
  require_true(strcmp(rendered, "#<compiler-node-borrow>") == 0,
               "rendering fails closed without exposing the borrowed value");
  free(rendered);
  jyt_value_release(borrow);

  callable = jyt_callable_named("contract", 1);
  rejected = jyt_callable_bind(callable, borrow_expr(node));
  require_true(rejected.kind == JYT_NIL, "callable capture rejects a borrow handle");
  jyt_value_release(rejected);

  rejected = hey_compiler_node_borrow_escape_guard(borrow_expr(node), "return");
  require_true(rejected.kind == JYT_NIL, "return boundary rejects a borrow handle");
  jyt_value_release(rejected);

  jyt_value_release(node);

  printf("ordinary_handle_created=true\n");
  printf("explicit_promotion_survives_owner_release=true\n");
  printf("copied_tokens_invalidate_together=true\n");
  printf("object_storage_rejected=true\n");
  printf("array_storage_rejected=true\n");
  printf("serialization_rejected=true\n");
  printf("callable_capture_rejected=true\n");
  printf("return_escape_rejected=true\n");

  jyt_runtime_error_silence_pop();
  hey_runtime_set_count_errors(0);
  jyt_runtime_clear_error();
  jyt_runtime_shutdown();
  return 0;
}
