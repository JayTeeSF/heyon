// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

static _Thread_local char hey_callable_thread_tag;

static void hey_callable_assert_one_thread(HeyCallable *callable) {
  uintptr_t self = (uintptr_t)&hey_callable_thread_tag;
  uintptr_t owner = 0;
  if (atomic_compare_exchange_strong_explicit(&callable->captures_thread, &owner, self, memory_order_relaxed,
                                              memory_order_relaxed) || owner == self)
    return;
  hey_rc_assert_fail("callable", "hey_callable_bound_at", (const void *)callable, 0,
                     "captured environment read by one thread (isolate the callable before a thread handoff)");
}

HeyValue hey_callable_bound_at(HeyValue value, long index) {
  if (index < 0 || value.kind != HEY_CALLABLE || !value.as.callable_value) return hey_nil();
  HeyValue environment = value.as.callable_value->environment;
  if (environment.kind != HEY_ARRAY || !environment.as.array_value || (size_t)index >= environment.as.array_value->count) return hey_nil();
  if (hey_rc_assert_enabled) hey_callable_assert_one_thread(value.as.callable_value);
  return hey_value_clone(hey_json_array_get_elem(environment.as.array_value, (size_t)index));
}

HEY_RT_INTERNAL HeyValue hey_callable_make(HeyKind kind, const char *name, long arity, HeyValue environment,
                                  const char *source, const char *source_path, long source_line) {
  hey_rt_containers_ensure_ops();
  HeyCallable *callable = (HeyCallable *)hey_xmalloc(sizeof(HeyCallable));
  atomic_init(&callable->refs, 1);
  callable->entry = NULL;
  callable->actor_step = NULL;
  callable->actor_state_count = 0;
  callable->binding = HEY_CALLABLE_BINDS_BY_POSITION;
  callable->name = hey_strdup(name ? name : "");
  callable->arity = arity;
  callable->min_positional = arity;
  callable->max_positional = arity;
  callable->environment = environment;
  callable->source = source && *source ? hey_strdup(source) : NULL;
  callable->source_path = source_path && *source_path ? hey_strdup(source_path) : NULL;
  callable->source_line = source_line;
  callable->worker = 0;
  atomic_init(&callable->captures_thread, (uintptr_t)0);
  HeyValue result = {0};
  result.kind = kind;
  result.as.callable_value = callable;
  return result;
}

HeyValue hey_callable_named(const char *name, long arity) {
  return hey_callable_make(HEY_CALLABLE, name, arity, hey_nil(), NULL, NULL, 0);
}

HeyValue hey_callable_direct(const char *name, long arity, HeyCallableEntry entry) {
  if (arity < 0 || !entry) {
    hey_runtime_error("compiled callable requires a nonnegative arity and direct entry");
    return hey_nil();
  }
  HeyValue value = hey_callable_named(name, arity);
  value.as.callable_value->entry = entry;
  return value;
}

HeyValue hey_actor_definition_direct(const char *name, long arity, HeyRecordActorStepFn step, int64_t state_count) {
  if (arity < 0 || state_count < 0 || !step) {
    hey_runtime_error("compiled actor definition requires a direct step entry and nonnegative layout");
    return hey_nil();
  }
  HeyValue value = hey_callable_make(HEY_ACTOR_DEFINITION, name, arity, hey_nil(), NULL, NULL, 0);
  value.as.callable_value->actor_step = step;
  value.as.callable_value->actor_state_count = state_count;
  return value;
}

HeyValue hey_callable_bind(HeyValue callable, HeyValue bound_value) {
  if (callable.kind != HEY_CALLABLE || !callable.as.callable_value) {
    hey_runtime_error("bind expects a callable value");
    hey_value_release(callable);
    hey_value_release(bound_value);
    return hey_nil();
  }
  if (callable.as.callable_value->arity <= 0) {
    hey_runtime_error("cannot bind an argument to a zero-arity callable");
    hey_value_release(callable);
    hey_value_release(bound_value);
    return hey_nil();
  }
  HeyJsonArray *bound = hey_json_array_new();
  HeyValue environment = callable.as.callable_value->environment;
  HeyJsonArray *prior = (environment.kind == HEY_ARRAY) ? environment.as.array_value : NULL;
  size_t prior_count = prior ? prior->count : 0;
  if (prior_count > 0) {
    if (prior_count >= SIZE_MAX - 1) {
      hey_runtime_error("compiled callable argument vector is too large");
      hey_value_release(hey_json_array_value_take(bound));
      hey_value_release(callable);
      hey_value_release(bound_value);
      return hey_nil();
    }
    HeyArrayRepr repr = hey_json_array_repr(prior);
    if (repr == HEY_ARRAY_REPR_I64 && bound_value.kind == HEY_INT) {
      hey_json_array_resize_storage(bound, prior_count + 1, HEY_ARRAY_REPR_I64);
      memcpy(bound->storage.i64_items, prior->storage.i64_items, prior_count * sizeof(int64_t));
      bound->count = prior_count;
    } else if (repr == HEY_ARRAY_REPR_F64 && bound_value.kind == HEY_FLOAT) {
      hey_json_array_resize_storage(bound, prior_count + 1, HEY_ARRAY_REPR_F64);
      memcpy(bound->storage.f64_items, prior->storage.f64_items, prior_count * sizeof(double));
      bound->count = prior_count;
    } else {
      hey_json_array_resize_storage(bound, prior_count + 1, HEY_ARRAY_REPR_BOXED);
      for (size_t i = 0; i < prior_count; i++) {
        /* A callable with captures belongs to one thread (hey_callable_bound_at enforces it under HEY_RC_ASSERT;
         * thread handoffs deep-isolate via hey_value_copy_isolated), so chained bind retains prior captures in O(1). */
        hey_json_array_append_take(bound, hey_callable_bound_at(callable, (long)i));
      }
    }
  }
  hey_json_array_append_take(bound, bound_value);
  long next_arity = callable.as.callable_value->binding == HEY_CALLABLE_BINDS_BY_DECLARATION
                      ? callable.as.callable_value->arity
                      : callable.as.callable_value->arity - 1;
  HeyValue result = hey_callable_make(HEY_CALLABLE, hey_callable_name(callable),
                                      next_arity,
                                      hey_json_array_value_take(bound),
                                      callable.as.callable_value->source,
                                      callable.as.callable_value->source_path,
                                      callable.as.callable_value->source_line);
  result.as.callable_value->entry = callable.as.callable_value->entry;
  result.as.callable_value->binding = callable.as.callable_value->binding;
  result.as.callable_value->worker = callable.as.callable_value->worker;
  result.as.callable_value->min_positional = callable.as.callable_value->min_positional;
  result.as.callable_value->max_positional = callable.as.callable_value->max_positional;

  hey_value_release(callable);
  return result;
}

const char *hey_callable_name(HeyValue value) {
  if ((value.kind != HEY_CALLABLE && value.kind != HEY_ACTOR_DEFINITION) || !value.as.callable_value) return "";
  return value.as.callable_value->name ? value.as.callable_value->name : "";
}

long hey_callable_arity(HeyValue value) {
  if ((value.kind != HEY_CALLABLE && value.kind != HEY_ACTOR_DEFINITION) || !value.as.callable_value) return -1;
  return value.as.callable_value->arity;
}

int hey_callable_is_actor_definition(HeyValue value) {
  return value.kind == HEY_ACTOR_DEFINITION && value.as.callable_value != NULL;
}

HeyValue hey_callable_environment(HeyValue value) {
  if ((value.kind != HEY_CALLABLE && value.kind != HEY_ACTOR_DEFINITION) || !value.as.callable_value) return hey_nil();
  /* I5 (b): ISOLATING deep copy -- callables are thread-shared, so a plain refs bump on their HeyJsonArray environment would race. */
  return hey_value_copy_isolated(value.as.callable_value->environment);
}

long hey_callable_bound_count(HeyValue value) {
  if (value.kind != HEY_CALLABLE || !value.as.callable_value) return 0;
  HeyValue environment = value.as.callable_value->environment;
  if (environment.kind != HEY_ARRAY || !environment.as.array_value) return 0;
  return (long)environment.as.array_value->count;
}

HEY_RT_INTERNAL void hey_callable_positional_range(HeyValue callable, long *min_out, long *max_out) {
  if (callable.kind != HEY_CALLABLE || !callable.as.callable_value) {
    *min_out = -1;
    *max_out = -1;
    return;
  }
  HeyCallable *def = callable.as.callable_value;
  if (def->binding != HEY_CALLABLE_BINDS_BY_DECLARATION) {
    *min_out = def->arity;
    *max_out = def->arity;
    return;
  }
  long bound = hey_callable_bound_count(callable);
  long min_p = def->min_positional;
  long max_p = def->max_positional < 0 ? LONG_MAX : def->max_positional;
  *min_out = min_p > bound ? min_p - bound : 0;
  *max_out = max_p == LONG_MAX ? LONG_MAX : (max_p > bound ? max_p - bound : 0);
}

static HeyValue hey_reflection_minimal_callable(HeyValue callable) {
  const char *name = hey_callable_name(callable);
  const char *dot = name ? strrchr(name, '.') : NULL;
  HeyCallable *metadata = callable.as.callable_value;
  HeyJsonObject *info = hey_json_object_new();
  hey_json_object_set_take(info, "function", hey_string(name));
  hey_json_object_set_take(info, "name", dot && dot[1] ? hey_string(dot + 1) : hey_string(name));
  hey_json_object_set_take(info, "kind", hey_string(hey_callable_is_actor_definition(callable) ? "actor" : metadata && metadata->worker ? "worker" : "fn"));
  hey_json_object_set_take(info, "arity", hey_int(hey_callable_arity(callable)));
  hey_json_object_set_take(info, "module", dot && dot > name ? hey_string_from_range(name, (size_t)(dot - name)) : hey_nil());
  hey_json_object_set_take(info, "source", metadata && metadata->source ? hey_string(metadata->source) : hey_nil());
  if (metadata && metadata->source_path && metadata->source_line > 0) {
    HeyJsonObject *location = hey_json_object_new();
    hey_json_object_set_take(location, "path", hey_string(metadata->source_path));
    hey_json_object_set_take(location, "line", hey_int(metadata->source_line));
    hey_json_object_set_take(info, "source_location", hey_json_value_take(location));
  } else {
    hey_json_object_set_take(info, "source_location", hey_nil());
  }
  return hey_json_value_take(info);
}

HeyValue hey_reflection_function_builtin(HeyValue callable) {
  if ((callable.kind != HEY_CALLABLE && callable.kind != HEY_ACTOR_DEFINITION) || !callable.as.callable_value) {
    hey_runtime_error("reflection expects a function, worker, or actor definition");
    hey_value_release(callable);
    return hey_nil();
  }
  HeyValue info = hey_reflection_minimal_callable(callable);
  hey_value_release(callable);
  return info;
}


HeyValue hey_reflection_arity_builtin(HeyValue callable) {
  long arity = hey_callable_arity(callable);
  if (arity < 0) hey_runtime_error("arity expects a function, worker, or actor definition");
  hey_value_release(callable);
  return arity < 0 ? hey_nil() : hey_int(arity);
}

HeyValue hey_reflection_function_name_builtin(HeyValue callable) {
  const char *name = hey_callable_name(callable);
  if (!name || !*name) {
    hey_runtime_error("function expects a function, worker, or actor definition");
    hey_value_release(callable);
    return hey_nil();
  }
  HeyValue out = hey_string(name);
  hey_value_release(callable);
  return out;
}

HeyValue hey_reflection_source_builtin(HeyValue callable) {
  HeyValue info = hey_reflection_function_builtin(callable);
  if (info.kind != HEY_JSON) return info;
  return hey_json_get_key(info, "source");
}

HeyValue hey_reflection_source_location_builtin(HeyValue callable) {
  HeyValue info = hey_reflection_function_builtin(callable);
  if (info.kind != HEY_JSON) return info;
  return hey_json_get_key(info, "source_location");
}

static HeyValue hey_eval_host_callable = {.kind = HEY_NIL};
static HeyValue hey_eval_host_ctx = {.kind = HEY_NIL};

HeyValue hey_eval_available_builtin(void) {
  return hey_bool(hey_eval_host_callable.kind == HEY_CALLABLE);
}

static HeyValue hey_eval_unavailable(HeyValue source) {
  hey_value_release(source);
  hey_runtime_error("source evaluation is available only in interactive hey; precompiled applications do not embed a compiler");
  return hey_nil();
}

static void hey_repl_apply_script_argv(HeyValue *argv_val) {
  if (!argv_val || argv_val->kind != HEY_ARRAY || !argv_val->as.array_value || argv_val->as.array_value->count == 0) {
    hey_runtime_set_argv(0, NULL);
    return;
  }
  HeyJsonArray *array = argv_val->as.array_value;
  int count = (int)array->count;
  char **items = (char **)hey_xmalloc(sizeof(char *) * (size_t)count);
  for (int i = 0; i < count; i++) {
    HeyValue elem = hey_json_array_get_elem(array, (size_t)i);
    size_t len = elem.kind == HEY_STRING ? hey_string_value_length(&elem) : 0;
    items[i] = (char *)hey_xmalloc(len + 1);
    if (len > 0) memcpy(items[i], hey_string_value_data(&elem), len);
    items[i][len] = '\0';
  }
  hey_runtime_set_argv(count, items);
  for (int i = 0; i < count; i++) free(items[i]);
  free(items);
}

static HeyValue hey_eval_dispatch_host(const char *mode, HeyValue source) {
  if (hey_eval_host_callable.kind != HEY_CALLABLE) return hey_eval_unavailable(source);
  HeyValue fn = hey_value_clone(hey_eval_host_callable);
  HeyValue ctx = hey_value_clone(hey_eval_host_ctx);
  HeyValue mval = hey_string(mode);
  HeyValue *argv[3] = {&ctx, &mval, &source};
  HeyValue *boxed = hey_llvm_callable_call_value(&fn, "eval", argv, 3);
  hey_value_release(fn);
  hey_value_release(ctx);
  hey_value_release(mval);
  hey_value_release(source);
  return hey_runtime_take_boxed_value(boxed, hey_nil());
}

HeyValue hey_eval_callable_builtin(HeyValue source) { return hey_eval_dispatch_host("callable", source); }
HeyValue hey_eval_expression_builtin(HeyValue source) { return hey_eval_dispatch_host("expression", source); }
HeyValue hey_eval_into_session_builtin(HeyValue source) {
  if (hey_eval_host_callable.kind == HEY_NIL && source.kind == HEY_JSON && source.as.json_value) {
    HeyValue *cb = hey_json_find_value_range(source.as.json_value, "__repl_eval", 11);
    HeyValue *ctx = hey_json_find_value_range(source.as.json_value, "__repl_eval_ctx", 15);
    HeyValue *job = hey_json_find_value_range(source.as.json_value, "__repl_job", 10);
    HeyValue *sargv = hey_json_find_value_range(source.as.json_value, "__repl_argv", 11);
    if (cb && cb->kind == HEY_CALLABLE) {
      hey_eval_host_callable = hey_value_clone(*cb);
      hey_eval_host_ctx = ctx ? hey_value_clone(*ctx) : hey_nil();
      if (job && hey_rt_actor_ops && hey_rt_actor_ops->jobs_mark_system_hidden) hey_rt_actor_ops->jobs_mark_system_hidden(*job);
      hey_repl_apply_script_argv(sargv);
      hey_value_release(source);
      return hey_bool(1);
    }
  }
  return hey_eval_dispatch_host("into_session", source);
}


HeyValue *hey_llvm_bool_value(int64_t value) {
  return hey_llvm_box_value(hey_bool(value != 0));
}

/* A compiled function or worker value: its native entry, its ownership effects (bit i: parameter i owns) and
 * its declaration's reflection record, as the interpreter reports it: `kind` is 0 for a function and 1 for a worker;
 * `source` is the declaration's text and `source_path`/`source_line` where it is written. Each string is static
 * readonly data the program owns. */
HeyValue *hey_llvm_callable_described_value(const char *name, long arity, HeyCallableEntry entry, long effects, long kind,
                                            const char *source, const char *source_path, long source_line,
                                            long binding) {
  if (kind != 0 && kind != 1) {
    hey_runtime_error("compiled callable declares an unknown reflection kind");
    return hey_llvm_box_value(hey_nil());
  }
  if (effects != 0) {
    hey_runtime_error("compiled callable declares unsupported ownership effects");
    return hey_llvm_box_value(hey_nil());
  }
  /* Only a function's spread-pair instance (one List and one Map parameter) binds by declaration. */
  if ((binding != HEY_CALLABLE_BINDS_BY_POSITION && binding != HEY_CALLABLE_BINDS_BY_DECLARATION) ||
      (binding == HEY_CALLABLE_BINDS_BY_DECLARATION && (kind != 0 || arity != 2))) {
    hey_runtime_error("compiled callable declares an unknown binding kind");
    return hey_llvm_box_value(hey_nil());
  }
  HeyValue value = hey_callable_direct(name, arity, entry);
  if (value.kind != HEY_CALLABLE) return hey_llvm_box_value(value);
  HeyCallable *callable = value.as.callable_value;
  callable->source = source && *source ? hey_strdup(source) : NULL;
  callable->source_path = source_path && *source_path ? hey_strdup(source_path) : NULL;
  callable->source_line = source_line;
  callable->worker = kind == 1;
  callable->binding = (int)binding;
  if (binding == HEY_CALLABLE_BINDS_BY_DECLARATION) {
    callable->min_positional = 0;
    callable->max_positional = LONG_MAX;
  }
  return hey_llvm_box_value(value);
}

HeyValue *hey_llvm_callable_described_decl_value(const char *name, long arity, HeyCallableEntry entry, long effects,
                                                 long kind, const char *source, const char *source_path,
                                                 long source_line, long binding, long min_pos, long max_pos) {
  HeyValue *boxed = hey_llvm_callable_described_value(name, arity, entry, effects, kind, source, source_path,
                                                      source_line, binding);
  if (boxed && boxed->kind == HEY_CALLABLE && boxed->as.callable_value) {
    boxed->as.callable_value->min_positional = min_pos;
    boxed->as.callable_value->max_positional = max_pos < 0 ? LONG_MAX : max_pos;
  }
  return boxed;
}

/* Enter a definition's native entry with `bound` captures of `callable` before borrowed `argv`.
 * Every compiled entry borrows its argument vector and returns an owned box. */
static HeyValue *hey_callable_enter_borrowed(HeyValue *callable, HeyCallable *definition, long bound, HeyValue **argv, long argc) {
  if (!bound) return definition->entry(argv, argc);
  long total = bound + argc;
  if ((size_t)total > SIZE_MAX / sizeof(HeyValue *)) {
    hey_runtime_error("compiled callable argument vector is too large");
    return hey_llvm_nil_value();
  }
  HeyValue **adapted = hey_xmalloc((size_t)total * sizeof(*adapted));
  for (long i = 0; i < bound; ++i) adapted[i] = hey_llvm_box_value(hey_callable_bound_at(*callable, i));
  for (long j = 0; j < argc; ++j) adapted[bound + j] = argv[j];
  int contained = hey_thread_errors.recovery != NULL;
  HeyRuntimeRecovery recovery;
  if (contained) {
    hey_runtime_owner_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      hey_runtime_recovery_pop(&recovery, 1);
      for (long i = 0; i < bound; ++i) hey_llvm_release_value_ptr(adapted[i]);
      free(adapted);
      hey_runtime_recovery_resume_outer();
      return hey_llvm_nil_value();
    }
  }
  HeyValue *result = definition->entry(adapted, total);
  if (contained) hey_runtime_owner_recovery_pop(&recovery);
  for (long i = 0; i < bound; ++i) hey_llvm_release_value_ptr(adapted[i]);
  free(adapted);
  return result;
}

static HeyValue *hey_callable_enter_packed_owned(HeyCallable *definition, HeyValue positional, HeyValue named) {
  HeyValue *packed[2] = {hey_llvm_box_value(positional), hey_llvm_box_value(named)};
  int contained = hey_thread_errors.recovery != NULL;
  HeyRuntimeRecovery recovery;
  if (contained) {
    hey_runtime_owner_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      hey_runtime_recovery_pop(&recovery, 1);
      hey_llvm_release_value_ptr(packed[0]);
      hey_llvm_release_value_ptr(packed[1]);
      hey_runtime_recovery_resume_outer();
      return hey_llvm_nil_value();
    }
  }
  HeyValue *result = definition->entry(packed, 2);
  if (contained) hey_runtime_owner_recovery_pop(&recovery);
  hey_llvm_release_value_ptr(packed[0]);
  hey_llvm_release_value_ptr(packed[1]);
  return result;
}

HeyValue *hey_llvm_callable_invoke(HeyValue *callable, HeyValue **argv, long argc) {
  if (!callable || callable->kind != HEY_CALLABLE || !callable->as.callable_value) {
    hey_rt_non_callable_error(callable);
    return hey_llvm_nil_value();
  }
  HeyCallable *definition = callable->as.callable_value;
  long bound = hey_callable_bound_count(*callable);
  if (definition->arity < 0 || argc < 0 || (argc > 0 && !argv) || bound < 0 || bound > LONG_MAX - definition->arity) {
    hey_runtime_error("invalid compiled callable argument vector");
    return hey_llvm_nil_value();
  }
  if (definition->binding == HEY_CALLABLE_BINDS_BY_DECLARATION) {
    if (!definition->entry || definition->arity != 2 || (size_t)(bound + argc) > SIZE_MAX / sizeof(HeyValue)) {
      hey_runtime_error("invalid compiled callable binding entry");
      return hey_llvm_nil_value();
    }
    long total = bound + argc;
    HeyValue *items = hey_xmalloc((size_t)(total > 0 ? total : 1) * sizeof(HeyValue));
    for (long i = 0; i < bound; ++i) items[i] = hey_callable_bound_at(*callable, i);
    for (long i = 0; i < argc; ++i) items[bound + i] = argv[i] ? hey_value_clone(*argv[i]) : hey_nil();
    HeyValue positional = hey_json_array_new_values((size_t)total, items);
    free(items);
    return hey_callable_enter_packed_owned(definition, positional, hey_json_empty_object());
  }
  if (argc != definition->arity) {
    size_t capacity = strlen(definition->name) + 96;
    char *message = hey_xmalloc(capacity);
    snprintf(message, capacity, "function %s expects %ld arguments", definition->name,
             definition->arity + bound);
    hey_runtime_error_take_range(HEY_FAILURE_NATIVE, message, strlen(message));
    return hey_llvm_nil_value();
  }
  if (!definition->entry) {
    hey_runtime_error("callable has no compiled entry");
    return hey_llvm_nil_value();
  }
  return hey_callable_enter_borrowed(callable, definition, bound, argv, argc);
}

HEY_RT_INTERNAL HeyValue *hey_rt_callable_invoke_owned_argv(HeyValue *callable, HeyValue **argv, long argc) {
  int contained = hey_thread_errors.recovery != NULL;
  HeyRuntimeRecovery recovery;
  if (contained) {
    hey_runtime_owner_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      hey_runtime_recovery_pop(&recovery, 1);
      for (long i = 0; i < argc; ++i) if (argv[i]) hey_llvm_release_value_ptr(argv[i]);
      hey_runtime_recovery_resume_outer();
      return hey_llvm_nil_value();
    }
  }
  HeyValue *result = hey_llvm_callable_invoke(callable, argv, argc);
  if (contained) hey_runtime_owner_recovery_pop(&recovery);
  for (long i = 0; i < argc; ++i) if (argv[i]) hey_llvm_release_value_ptr(argv[i]);
  return result;
}

/* A dynamic call that hands over the arguments named in `transfer` (bit j: argument j), as MIR planned them. */

/* A structured indirect call (MIR4210) borrows the callable and every
 * argument and returns an owned result. Like the interpreter, a value that is
 * not a callable or a wrong argument count fails at the call, naming the
 * callee as written at the call site; arguments were already evaluated. */
HeyValue *hey_llvm_callable_call_value(HeyValue *callable, const char *callee, HeyValue **argv, long argc) {
  const char *name = callee ? callee : "";
  if (!callable || callable->kind != HEY_CALLABLE || !callable->as.callable_value) {
    const char *kind = callable ? hey_shape_kind_name(*callable) : "nil";
    size_t capacity = strlen(name) + strlen(kind) + 64;
    char *message = hey_xmalloc(capacity);
    snprintf(message, capacity, "attempted to call a non-callable value: `%s` is %s", name, kind);
    hey_runtime_error(message);
    free(message);
    return hey_llvm_nil_value();
  }
  long arity = hey_callable_arity(*callable);
  if (argc != arity && callable->as.callable_value->binding != HEY_CALLABLE_BINDS_BY_DECLARATION) {
    size_t capacity = strlen(name) + 96;
    char *message = hey_xmalloc(capacity);
    snprintf(message, capacity, "function %s expects %ld arguments", name, arity);
    hey_runtime_error(message);
    free(message);
    return hey_llvm_nil_value();
  }
  return hey_llvm_callable_invoke(callable, argv, argc);
}

static HeyValue *hey_callable_invoke_unpacked_guarded(HeyValue *callable, HeyValue **unpacked, long pos_count) {
  int contained = hey_thread_errors.recovery != NULL;
  HeyRuntimeRecovery recovery;
  if (contained) {
    hey_runtime_owner_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      hey_runtime_recovery_pop(&recovery, 1);
      for (long i = 0; i < pos_count; ++i) hey_llvm_release_value_ptr(unpacked[i]);
      free(unpacked);
      hey_runtime_recovery_resume_outer();
      return hey_llvm_nil_value();
    }
  }
  HeyValue *result = hey_llvm_callable_invoke(callable, unpacked, pos_count);
  if (contained) hey_runtime_owner_recovery_pop(&recovery);
  for (long i = 0; i < pos_count; ++i) hey_llvm_release_value_ptr(unpacked[i]);
  free(unpacked);
  return result;
}

HeyValue *hey_llvm_callable_call_packed_value(HeyValue *callable, const char *callee, HeyValue *positional_box,
                                              HeyValue *named_box) {
  const char *name = callee ? callee : "";
  if (!callable || callable->kind != HEY_CALLABLE || !callable->as.callable_value) {
    const char *kind = callable ? hey_shape_kind_name(*callable) : "nil";
    size_t capacity = strlen(name) + strlen(kind) + 64;
    char *message = hey_xmalloc(capacity);
    snprintf(message, capacity, "attempted to call a non-callable value: `%s` is %s", name, kind);
    hey_runtime_error(message);
    free(message);
    return hey_llvm_nil_value();
  }
  HeyCallable *definition = callable->as.callable_value;
  long bound = hey_callable_bound_count(*callable);
  const HeyJsonArray *pos_arr =
      (positional_box && positional_box->kind == HEY_ARRAY) ? positional_box->as.array_value : NULL;
  const HeyJsonObject *kw_obj = (named_box && named_box->kind == HEY_JSON) ? named_box->as.json_value : NULL;
  long pos_count = pos_arr ? (long)pos_arr->count : 0;
  long kw_count = kw_obj ? (long)kw_obj->count : 0;
  if (definition->binding == HEY_CALLABLE_BINDS_BY_DECLARATION) {
    if (!definition->entry || definition->arity != 2 || bound < 0 || pos_count < 0 ||
        (size_t)(bound + pos_count) > SIZE_MAX / sizeof(HeyValue)) {
      hey_runtime_error("invalid compiled callable binding entry");
      return hey_llvm_nil_value();
    }
    HeyValue positional;
    if (bound == 0 && positional_box && positional_box->kind == HEY_ARRAY) {
      positional = hey_value_clone(*positional_box);
    } else {
      long total = bound + pos_count;
      HeyValue *items = hey_xmalloc((size_t)(total > 0 ? total : 1) * sizeof(HeyValue));
      for (long i = 0; i < bound; ++i) items[i] = hey_callable_bound_at(*callable, i);
      for (long i = 0; i < pos_count; ++i) items[bound + i] = hey_value_clone(hey_json_array_get_elem(pos_arr, (size_t)i));
      positional = hey_json_array_new_values((size_t)total, items);
      free(items);
    }
    HeyValue named = (named_box && named_box->kind == HEY_JSON) ? hey_value_clone(*named_box) : hey_json_empty_object();
    return hey_callable_enter_packed_owned(definition, positional, named);
  }
  if (kw_count > 0) {
    const char *bad_key = hey_json_key_at(kw_obj, 0);
    if (!bad_key) bad_key = "";
    size_t capacity = strlen(bad_key) + 64;
    char *message = hey_xmalloc(capacity);
    snprintf(message, capacity, "the called function has no keyword parameter %s", bad_key);
    hey_runtime_error_take_range(HEY_FAILURE_NATIVE, message, strlen(message));
    return hey_llvm_nil_value();
  }
  if (pos_count != definition->arity) {
    long expected_pos = definition->arity;
    if (pos_count > definition->arity) {
      char message[128];
      snprintf(message, sizeof(message), "too many arguments: the called function takes %ld positional argument%s",
               expected_pos, expected_pos == 1 ? "" : "s");
      hey_runtime_error(message);
    } else {
      size_t capacity = strlen(name) + 96;
      char *message = hey_xmalloc(capacity);
      snprintf(message, capacity, "function %s expects %ld arguments", name, expected_pos);
      hey_runtime_error_take_range(HEY_FAILURE_NATIVE, message, strlen(message));
    }
    return hey_llvm_nil_value();
  }
  HeyValue **unpacked = pos_count > 0 ? hey_xmalloc((size_t)pos_count * sizeof(*unpacked)) : NULL;
  for (long i = 0; i < pos_count; ++i) {
    unpacked[i] = hey_llvm_box_value(hey_value_clone(hey_json_array_get_elem(pos_arr, (size_t)i)));
  }
  return hey_callable_invoke_unpacked_guarded(callable, unpacked, pos_count);
}

HeyValue *hey_llvm_actor_definition_value(const char *name, int64_t arity, HeyRecordActorStepFn step, int64_t state_count) {
  return hey_llvm_box_value(hey_actor_definition_direct(name ? name : "", (long)arity, step, state_count));
}

HeyValue *hey_llvm_callable_bind_value(HeyValue *callable, HeyValue *bound_value) {
  HeyValue c = callable ? hey_value_clone(*callable) : hey_nil();
  HeyValue b = bound_value ? hey_value_clone(*bound_value) : hey_nil();
  return hey_llvm_box_value(hey_callable_bind(c, b));
}


HEY_RT_INTERNAL void hey_rt_non_callable_error(HeyValue *value) {
  char message[192];
  const char *got;
  if (!value) got = "nothing (null argument)";
  else if (value->kind == HEY_CALLABLE) got = "a callable with no backing definition";
  else got = hey_shape_kind_name(*value);
  snprintf(message, sizeof(message),
           "attempted to call a non-callable value, received %s", got);
  hey_runtime_error(message);
}



static const char *hey_reflection_modules_json_ptr = NULL;
static size_t hey_reflection_modules_json_len = 0;

void hey_mir_rt_register_reflection_modules(const char *json, int64_t len) {
  hey_reflection_modules_json_ptr = json;
  hey_reflection_modules_json_len = len > 0 ? (size_t)len : 0;
}

HeyValue *hey_llvm_reflection_modules_json_value(void) {
  if (!hey_reflection_modules_json_ptr || hey_reflection_modules_json_len == 0) {
    return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_box_value(hey_string_from_range(hey_reflection_modules_json_ptr, hey_reflection_modules_json_len));
}

HeyValue *hey_llvm_reflection_function_value(HeyValue *callable) { return hey_llvm_box_value(hey_reflection_function_builtin(callable ? hey_value_clone(*callable) : hey_nil())); }
HeyValue *hey_llvm_reflection_arity_value(HeyValue *callable) { return hey_llvm_box_value(hey_reflection_arity_builtin(callable ? hey_value_clone(*callable) : hey_nil())); }
HeyValue *hey_llvm_reflection_source_value(HeyValue *callable) { return hey_llvm_box_value(hey_reflection_source_builtin(callable ? hey_value_clone(*callable) : hey_nil())); }
HeyValue *hey_llvm_reflection_source_location_value(HeyValue *callable) { return hey_llvm_box_value(hey_reflection_source_location_builtin(callable ? hey_value_clone(*callable) : hey_nil())); }
HeyValue *hey_llvm_reflection_function_name_value(HeyValue *callable) { return hey_llvm_box_value(hey_reflection_function_name_builtin(callable ? hey_value_clone(*callable) : hey_nil())); }
HeyValue *hey_llvm_eval_available_value(void) { return hey_llvm_box_value(hey_eval_available_builtin()); }
HeyValue *hey_llvm_eval_callable_value(HeyValue *source) { return hey_llvm_box_value(hey_eval_callable_builtin(source ? hey_value_clone(*source) : hey_nil())); }
HeyValue *hey_llvm_eval_expression_value(HeyValue *source) { return hey_llvm_box_value(hey_eval_expression_builtin(source ? hey_value_clone(*source) : hey_nil())); }
HeyValue *hey_llvm_eval_into_session_value(HeyValue *source) { return hey_llvm_box_value(hey_eval_into_session_builtin(source ? hey_value_clone(*source) : hey_nil())); }


