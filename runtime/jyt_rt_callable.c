// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

static _Thread_local char jyt_callable_thread_tag;

static void jyt_callable_assert_one_thread(JytCallable *callable) {
  uintptr_t self = (uintptr_t)&jyt_callable_thread_tag;
  uintptr_t owner = 0;
  if (atomic_compare_exchange_strong_explicit(&callable->captures_thread, &owner, self, memory_order_relaxed,
                                              memory_order_relaxed) || owner == self)
    return;
  jyt_rc_assert_fail("callable", "jyt_callable_bound_at", (const void *)callable, 0,
                     "captured environment read by one thread (isolate the callable before a thread handoff)");
}

JytValue jyt_callable_bound_at(JytValue value, long index) {
  if (index < 0 || value.kind != JYT_CALLABLE || !value.as.callable_value) return jyt_nil();
  JytValue environment = value.as.callable_value->environment;
  if (environment.kind != JYT_ARRAY || !environment.as.array_value || (size_t)index >= environment.as.array_value->count) return jyt_nil();
  if (jyt_rc_assert_enabled) jyt_callable_assert_one_thread(value.as.callable_value);
  return jyt_value_clone(jyt_json_array_get_elem(environment.as.array_value, (size_t)index));
}

JYT_RT_INTERNAL JytValue jyt_callable_make(JytKind kind, const char *name, long arity, JytValue environment,
                                  const char *source, const char *source_path, long source_line) {
  jyt_rt_containers_ensure_ops();
  JytCallable *callable = (JytCallable *)jyt_xmalloc(sizeof(JytCallable));
  atomic_init(&callable->refs, 1);
  callable->entry = NULL;
  callable->actor_step = NULL;
  callable->actor_state_count = 0;
  callable->binding = JYT_CALLABLE_BINDS_BY_POSITION;
  callable->name = jyt_strdup(name ? name : "");
  callable->arity = arity;
  callable->min_positional = arity;
  callable->max_positional = arity;
  callable->environment = environment;
  callable->source = source && *source ? jyt_strdup(source) : NULL;
  callable->source_path = source_path && *source_path ? jyt_strdup(source_path) : NULL;
  callable->source_line = source_line;
  callable->worker = 0;
  atomic_init(&callable->captures_thread, (uintptr_t)0);
  JytValue result = {0};
  result.kind = kind;
  result.as.callable_value = callable;
  return result;
}

JytValue jyt_callable_named(const char *name, long arity) {
  return jyt_callable_make(JYT_CALLABLE, name, arity, jyt_nil(), NULL, NULL, 0);
}

JytValue jyt_callable_direct(const char *name, long arity, JytCallableEntry entry) {
  if (arity < 0 || !entry) {
    jyt_runtime_error("compiled callable requires a nonnegative arity and direct entry");
    return jyt_nil();
  }
  JytValue value = jyt_callable_named(name, arity);
  value.as.callable_value->entry = entry;
  return value;
}

JytValue jyt_actor_definition_direct(const char *name, long arity, JytRecordActorStepFn step, int64_t state_count) {
  if (arity < 0 || state_count < 0 || !step) {
    jyt_runtime_error("compiled actor definition requires a direct step entry and nonnegative layout");
    return jyt_nil();
  }
  JytValue value = jyt_callable_make(JYT_ACTOR_DEFINITION, name, arity, jyt_nil(), NULL, NULL, 0);
  value.as.callable_value->actor_step = step;
  value.as.callable_value->actor_state_count = state_count;
  return value;
}

JytValue jyt_callable_bind(JytValue callable, JytValue bound_value) {
  if (callable.kind != JYT_CALLABLE || !callable.as.callable_value) {
    jyt_runtime_error("bind expects a callable value");
    jyt_value_release(callable);
    jyt_value_release(bound_value);
    return jyt_nil();
  }
  if (callable.as.callable_value->arity <= 0) {
    jyt_runtime_error("cannot bind an argument to a zero-arity callable");
    jyt_value_release(callable);
    jyt_value_release(bound_value);
    return jyt_nil();
  }
  JytJsonArray *bound = jyt_json_array_new();
  JytValue environment = callable.as.callable_value->environment;
  JytJsonArray *prior = (environment.kind == JYT_ARRAY) ? environment.as.array_value : NULL;
  size_t prior_count = prior ? prior->count : 0;
  if (prior_count > 0) {
    if (prior_count >= SIZE_MAX - 1) {
      jyt_runtime_error("compiled callable argument vector is too large");
      jyt_value_release(jyt_json_array_value_take(bound));
      jyt_value_release(callable);
      jyt_value_release(bound_value);
      return jyt_nil();
    }
    JytArrayRepr repr = jyt_json_array_repr(prior);
    if (repr == JYT_ARRAY_REPR_I64 && bound_value.kind == JYT_INT) {
      jyt_json_array_resize_storage(bound, prior_count + 1, JYT_ARRAY_REPR_I64);
      memcpy(bound->storage.i64_items, prior->storage.i64_items, prior_count * sizeof(int64_t));
      bound->count = prior_count;
    } else if (repr == JYT_ARRAY_REPR_F64 && bound_value.kind == JYT_FLOAT) {
      jyt_json_array_resize_storage(bound, prior_count + 1, JYT_ARRAY_REPR_F64);
      memcpy(bound->storage.f64_items, prior->storage.f64_items, prior_count * sizeof(double));
      bound->count = prior_count;
    } else {
      jyt_json_array_resize_storage(bound, prior_count + 1, JYT_ARRAY_REPR_BOXED);
      for (size_t i = 0; i < prior_count; i++) {
        /* A callable with captures belongs to one thread (jyt_callable_bound_at enforces it under JYT_RC_ASSERT;
         * thread handoffs deep-isolate via jyt_value_copy_isolated), so chained bind retains prior captures in O(1). */
        jyt_json_array_append_take(bound, jyt_callable_bound_at(callable, (long)i));
      }
    }
  }
  jyt_json_array_append_take(bound, bound_value);
  long next_arity = callable.as.callable_value->binding == JYT_CALLABLE_BINDS_BY_DECLARATION
                      ? callable.as.callable_value->arity
                      : callable.as.callable_value->arity - 1;
  JytValue result = jyt_callable_make(JYT_CALLABLE, jyt_callable_name(callable),
                                      next_arity,
                                      jyt_json_array_value_take(bound),
                                      callable.as.callable_value->source,
                                      callable.as.callable_value->source_path,
                                      callable.as.callable_value->source_line);
  result.as.callable_value->entry = callable.as.callable_value->entry;
  result.as.callable_value->binding = callable.as.callable_value->binding;
  result.as.callable_value->worker = callable.as.callable_value->worker;
  result.as.callable_value->min_positional = callable.as.callable_value->min_positional;
  result.as.callable_value->max_positional = callable.as.callable_value->max_positional;

  jyt_value_release(callable);
  return result;
}

const char *jyt_callable_name(JytValue value) {
  if ((value.kind != JYT_CALLABLE && value.kind != JYT_ACTOR_DEFINITION) || !value.as.callable_value) return "";
  return value.as.callable_value->name ? value.as.callable_value->name : "";
}

long jyt_callable_arity(JytValue value) {
  if ((value.kind != JYT_CALLABLE && value.kind != JYT_ACTOR_DEFINITION) || !value.as.callable_value) return -1;
  return value.as.callable_value->arity;
}

int jyt_callable_is_actor_definition(JytValue value) {
  return value.kind == JYT_ACTOR_DEFINITION && value.as.callable_value != NULL;
}

JytValue jyt_callable_environment(JytValue value) {
  if ((value.kind != JYT_CALLABLE && value.kind != JYT_ACTOR_DEFINITION) || !value.as.callable_value) return jyt_nil();
  /* I5 (b): ISOLATING deep copy -- callables are thread-shared, so a plain refs bump on their JytJsonArray environment would race. */
  return jyt_value_copy_isolated(value.as.callable_value->environment);
}

long jyt_callable_bound_count(JytValue value) {
  if (value.kind != JYT_CALLABLE || !value.as.callable_value) return 0;
  JytValue environment = value.as.callable_value->environment;
  if (environment.kind != JYT_ARRAY || !environment.as.array_value) return 0;
  return (long)environment.as.array_value->count;
}

JYT_RT_INTERNAL void jyt_callable_positional_range(JytValue callable, long *min_out, long *max_out) {
  if (callable.kind != JYT_CALLABLE || !callable.as.callable_value) {
    *min_out = -1;
    *max_out = -1;
    return;
  }
  JytCallable *def = callable.as.callable_value;
  if (def->binding != JYT_CALLABLE_BINDS_BY_DECLARATION) {
    *min_out = def->arity;
    *max_out = def->arity;
    return;
  }
  long bound = jyt_callable_bound_count(callable);
  long min_p = def->min_positional;
  long max_p = def->max_positional < 0 ? LONG_MAX : def->max_positional;
  *min_out = min_p > bound ? min_p - bound : 0;
  *max_out = max_p == LONG_MAX ? LONG_MAX : (max_p > bound ? max_p - bound : 0);
}

static JytValue jyt_reflection_minimal_callable(JytValue callable) {
  const char *name = jyt_callable_name(callable);
  const char *dot = name ? strrchr(name, '.') : NULL;
  JytCallable *metadata = callable.as.callable_value;
  JytJsonObject *info = jyt_json_object_new();
  jyt_json_object_set_take(info, "function", jyt_string(name));
  jyt_json_object_set_take(info, "name", dot && dot[1] ? jyt_string(dot + 1) : jyt_string(name));
  jyt_json_object_set_take(info, "kind", jyt_string(jyt_callable_is_actor_definition(callable) ? "actor" : metadata && metadata->worker ? "worker" : "fn"));
  jyt_json_object_set_take(info, "arity", jyt_int(jyt_callable_arity(callable)));
  jyt_json_object_set_take(info, "module", dot && dot > name ? jyt_string_from_range(name, (size_t)(dot - name)) : jyt_nil());
  jyt_json_object_set_take(info, "source", metadata && metadata->source ? jyt_string(metadata->source) : jyt_nil());
  if (metadata && metadata->source_path && metadata->source_line > 0) {
    JytJsonObject *location = jyt_json_object_new();
    jyt_json_object_set_take(location, "path", jyt_string(metadata->source_path));
    jyt_json_object_set_take(location, "line", jyt_int(metadata->source_line));
    jyt_json_object_set_take(info, "source_location", jyt_json_value_take(location));
  } else {
    jyt_json_object_set_take(info, "source_location", jyt_nil());
  }
  return jyt_json_value_take(info);
}

JytValue jyt_reflection_function_builtin(JytValue callable) {
  if ((callable.kind != JYT_CALLABLE && callable.kind != JYT_ACTOR_DEFINITION) || !callable.as.callable_value) {
    jyt_runtime_error("reflection expects a function, worker, or actor definition");
    jyt_value_release(callable);
    return jyt_nil();
  }
  JytValue info = jyt_reflection_minimal_callable(callable);
  jyt_value_release(callable);
  return info;
}


JytValue jyt_reflection_arity_builtin(JytValue callable) {
  long arity = jyt_callable_arity(callable);
  if (arity < 0) jyt_runtime_error("arity expects a function, worker, or actor definition");
  jyt_value_release(callable);
  return arity < 0 ? jyt_nil() : jyt_int(arity);
}

JytValue jyt_reflection_function_name_builtin(JytValue callable) {
  const char *name = jyt_callable_name(callable);
  if (!name || !*name) {
    jyt_runtime_error("function expects a function, worker, or actor definition");
    jyt_value_release(callable);
    return jyt_nil();
  }
  JytValue out = jyt_string(name);
  jyt_value_release(callable);
  return out;
}

JytValue jyt_reflection_source_builtin(JytValue callable) {
  JytValue info = jyt_reflection_function_builtin(callable);
  if (info.kind != JYT_JSON) return info;
  return jyt_json_get_key(info, "source");
}

JytValue jyt_reflection_source_location_builtin(JytValue callable) {
  JytValue info = jyt_reflection_function_builtin(callable);
  if (info.kind != JYT_JSON) return info;
  return jyt_json_get_key(info, "source_location");
}

static JytValue jyt_eval_host_callable = {.kind = JYT_NIL};
static JytValue jyt_eval_host_ctx = {.kind = JYT_NIL};

JytValue jyt_eval_available_builtin(void) {
  return jyt_bool(jyt_eval_host_callable.kind == JYT_CALLABLE);
}

static JytValue jyt_eval_unavailable(JytValue source) {
  jyt_value_release(source);
  jyt_runtime_error("source evaluation is available only in interactive hey; precompiled applications do not embed a compiler");
  return jyt_nil();
}

static void jyt_repl_apply_script_argv(JytValue *argv_val) {
  if (!argv_val || argv_val->kind != JYT_ARRAY || !argv_val->as.array_value || argv_val->as.array_value->count == 0) {
    jyt_runtime_set_argv(0, NULL);
    return;
  }
  JytJsonArray *array = argv_val->as.array_value;
  int count = (int)array->count;
  char **items = (char **)jyt_xmalloc(sizeof(char *) * (size_t)count);
  for (int i = 0; i < count; i++) {
    JytValue elem = jyt_json_array_get_elem(array, (size_t)i);
    size_t len = elem.kind == JYT_STRING ? jyt_string_value_length(&elem) : 0;
    items[i] = (char *)jyt_xmalloc(len + 1);
    if (len > 0) memcpy(items[i], jyt_string_value_data(&elem), len);
    items[i][len] = '\0';
  }
  jyt_runtime_set_argv(count, items);
  for (int i = 0; i < count; i++) free(items[i]);
  free(items);
}

static JytValue jyt_eval_dispatch_host(const char *mode, JytValue source) {
  if (jyt_eval_host_callable.kind != JYT_CALLABLE) return jyt_eval_unavailable(source);
  JytValue fn = jyt_value_clone(jyt_eval_host_callable);
  JytValue ctx = jyt_value_clone(jyt_eval_host_ctx);
  JytValue mval = jyt_string(mode);
  JytValue *argv[3] = {&ctx, &mval, &source};
  JytValue *boxed = jyt_llvm_callable_call_value(&fn, "eval", argv, 3);
  jyt_value_release(fn);
  jyt_value_release(ctx);
  jyt_value_release(mval);
  jyt_value_release(source);
  return jyt_runtime_take_boxed_value(boxed, jyt_nil());
}

JytValue jyt_eval_callable_builtin(JytValue source) { return jyt_eval_dispatch_host("callable", source); }
JytValue jyt_eval_expression_builtin(JytValue source) { return jyt_eval_dispatch_host("expression", source); }
JytValue jyt_eval_into_session_builtin(JytValue source) {
  if (jyt_eval_host_callable.kind == JYT_NIL && source.kind == JYT_JSON && source.as.json_value) {
    JytValue *cb = jyt_json_find_value_range(source.as.json_value, "__repl_eval", 11);
    JytValue *ctx = jyt_json_find_value_range(source.as.json_value, "__repl_eval_ctx", 15);
    JytValue *job = jyt_json_find_value_range(source.as.json_value, "__repl_job", 10);
    JytValue *sargv = jyt_json_find_value_range(source.as.json_value, "__repl_argv", 11);
    if (cb && cb->kind == JYT_CALLABLE) {
      jyt_eval_host_callable = jyt_value_clone(*cb);
      jyt_eval_host_ctx = ctx ? jyt_value_clone(*ctx) : jyt_nil();
      if (job && jyt_rt_actor_ops && jyt_rt_actor_ops->jobs_mark_system_hidden) jyt_rt_actor_ops->jobs_mark_system_hidden(*job);
      jyt_repl_apply_script_argv(sargv);
      jyt_value_release(source);
      return jyt_bool(1);
    }
  }
  return jyt_eval_dispatch_host("into_session", source);
}


JytValue *jyt_llvm_bool_value(int64_t value) {
  return jyt_llvm_box_value(jyt_bool(value != 0));
}

/* A compiled function or worker value: its native entry, its ownership effects (bit i: parameter i owns) and
 * its declaration's reflection record, as the interpreter reports it: `kind` is 0 for a function and 1 for a worker;
 * `source` is the declaration's text and `source_path`/`source_line` where it is written. Each string is static
 * readonly data the program owns. */
JytValue *jyt_llvm_callable_described_value(const char *name, long arity, JytCallableEntry entry, long effects, long kind,
                                            const char *source, const char *source_path, long source_line,
                                            long binding) {
  if (kind != 0 && kind != 1) {
    jyt_runtime_error("compiled callable declares an unknown reflection kind");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (effects != 0) {
    jyt_runtime_error("compiled callable declares unsupported ownership effects");
    return jyt_llvm_box_value(jyt_nil());
  }
  /* Only a function's spread-pair instance (one List and one Map parameter) binds by declaration. */
  if ((binding != JYT_CALLABLE_BINDS_BY_POSITION && binding != JYT_CALLABLE_BINDS_BY_DECLARATION) ||
      (binding == JYT_CALLABLE_BINDS_BY_DECLARATION && (kind != 0 || arity != 2))) {
    jyt_runtime_error("compiled callable declares an unknown binding kind");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytValue value = jyt_callable_direct(name, arity, entry);
  if (value.kind != JYT_CALLABLE) return jyt_llvm_box_value(value);
  JytCallable *callable = value.as.callable_value;
  callable->source = source && *source ? jyt_strdup(source) : NULL;
  callable->source_path = source_path && *source_path ? jyt_strdup(source_path) : NULL;
  callable->source_line = source_line;
  callable->worker = kind == 1;
  callable->binding = (int)binding;
  if (binding == JYT_CALLABLE_BINDS_BY_DECLARATION) {
    callable->min_positional = 0;
    callable->max_positional = LONG_MAX;
  }
  return jyt_llvm_box_value(value);
}

JytValue *jyt_llvm_callable_described_decl_value(const char *name, long arity, JytCallableEntry entry, long effects,
                                                 long kind, const char *source, const char *source_path,
                                                 long source_line, long binding, long min_pos, long max_pos) {
  JytValue *boxed = jyt_llvm_callable_described_value(name, arity, entry, effects, kind, source, source_path,
                                                      source_line, binding);
  if (boxed && boxed->kind == JYT_CALLABLE && boxed->as.callable_value) {
    boxed->as.callable_value->min_positional = min_pos;
    boxed->as.callable_value->max_positional = max_pos < 0 ? LONG_MAX : max_pos;
  }
  return boxed;
}

/* Enter a definition's native entry with `bound` captures of `callable` before borrowed `argv`.
 * Every compiled entry borrows its argument vector and returns an owned box. */
static JytValue *jyt_callable_enter_borrowed(JytValue *callable, JytCallable *definition, long bound, JytValue **argv, long argc) {
  if (!bound) return definition->entry(argv, argc);
  long total = bound + argc;
  if ((size_t)total > SIZE_MAX / sizeof(JytValue *)) {
    jyt_runtime_error("compiled callable argument vector is too large");
    return jyt_llvm_nil_value();
  }
  JytValue **adapted = jyt_xmalloc((size_t)total * sizeof(*adapted));
  for (long i = 0; i < bound; ++i) adapted[i] = jyt_llvm_box_value(jyt_callable_bound_at(*callable, i));
  for (long j = 0; j < argc; ++j) adapted[bound + j] = argv[j];
  int contained = jyt_thread_errors.recovery != NULL;
  JytRuntimeRecovery recovery;
  if (contained) {
    jyt_runtime_owner_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      jyt_runtime_recovery_pop(&recovery, 1);
      for (long i = 0; i < bound; ++i) jyt_llvm_release_value_ptr(adapted[i]);
      free(adapted);
      jyt_runtime_recovery_resume_outer();
      return jyt_llvm_nil_value();
    }
  }
  JytValue *result = definition->entry(adapted, total);
  if (contained) jyt_runtime_owner_recovery_pop(&recovery);
  for (long i = 0; i < bound; ++i) jyt_llvm_release_value_ptr(adapted[i]);
  free(adapted);
  return result;
}

static JytValue *jyt_callable_enter_packed_owned(JytCallable *definition, JytValue positional, JytValue named) {
  JytValue *packed[2] = {jyt_llvm_box_value(positional), jyt_llvm_box_value(named)};
  int contained = jyt_thread_errors.recovery != NULL;
  JytRuntimeRecovery recovery;
  if (contained) {
    jyt_runtime_owner_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      jyt_runtime_recovery_pop(&recovery, 1);
      jyt_llvm_release_value_ptr(packed[0]);
      jyt_llvm_release_value_ptr(packed[1]);
      jyt_runtime_recovery_resume_outer();
      return jyt_llvm_nil_value();
    }
  }
  JytValue *result = definition->entry(packed, 2);
  if (contained) jyt_runtime_owner_recovery_pop(&recovery);
  jyt_llvm_release_value_ptr(packed[0]);
  jyt_llvm_release_value_ptr(packed[1]);
  return result;
}

JytValue *jyt_llvm_callable_invoke(JytValue *callable, JytValue **argv, long argc) {
  if (!callable || callable->kind != JYT_CALLABLE || !callable->as.callable_value) {
    jyt_rt_non_callable_error(callable);
    return jyt_llvm_nil_value();
  }
  JytCallable *definition = callable->as.callable_value;
  long bound = jyt_callable_bound_count(*callable);
  if (definition->arity < 0 || argc < 0 || (argc > 0 && !argv) || bound < 0 || bound > LONG_MAX - definition->arity) {
    jyt_runtime_error("invalid compiled callable argument vector");
    return jyt_llvm_nil_value();
  }
  if (definition->binding == JYT_CALLABLE_BINDS_BY_DECLARATION) {
    if (!definition->entry || definition->arity != 2 || (size_t)(bound + argc) > SIZE_MAX / sizeof(JytValue)) {
      jyt_runtime_error("invalid compiled callable binding entry");
      return jyt_llvm_nil_value();
    }
    long total = bound + argc;
    JytValue *items = jyt_xmalloc((size_t)(total > 0 ? total : 1) * sizeof(JytValue));
    for (long i = 0; i < bound; ++i) items[i] = jyt_callable_bound_at(*callable, i);
    for (long i = 0; i < argc; ++i) items[bound + i] = argv[i] ? jyt_value_clone(*argv[i]) : jyt_nil();
    JytValue positional = jyt_json_array_new_values((size_t)total, items);
    free(items);
    return jyt_callable_enter_packed_owned(definition, positional, jyt_json_empty_object());
  }
  if (argc != definition->arity) {
    size_t capacity = strlen(definition->name) + 96;
    char *message = jyt_xmalloc(capacity);
    snprintf(message, capacity, "function %s expects %ld arguments", definition->name,
             definition->arity + bound);
    jyt_runtime_error_take_range(JYT_FAILURE_NATIVE, message, strlen(message));
    return jyt_llvm_nil_value();
  }
  if (!definition->entry) {
    jyt_runtime_error("callable has no compiled entry");
    return jyt_llvm_nil_value();
  }
  return jyt_callable_enter_borrowed(callable, definition, bound, argv, argc);
}

JYT_RT_INTERNAL JytValue *jyt_rt_callable_invoke_owned_argv(JytValue *callable, JytValue **argv, long argc) {
  int contained = jyt_thread_errors.recovery != NULL;
  JytRuntimeRecovery recovery;
  if (contained) {
    jyt_runtime_owner_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      jyt_runtime_recovery_pop(&recovery, 1);
      for (long i = 0; i < argc; ++i) if (argv[i]) jyt_llvm_release_value_ptr(argv[i]);
      jyt_runtime_recovery_resume_outer();
      return jyt_llvm_nil_value();
    }
  }
  JytValue *result = jyt_llvm_callable_invoke(callable, argv, argc);
  if (contained) jyt_runtime_owner_recovery_pop(&recovery);
  for (long i = 0; i < argc; ++i) if (argv[i]) jyt_llvm_release_value_ptr(argv[i]);
  return result;
}

/* A dynamic call that hands over the arguments named in `transfer` (bit j: argument j), as MIR planned them. */

/* A structured indirect call (MIR4210) borrows the callable and every
 * argument and returns an owned result. Like the interpreter, a value that is
 * not a callable or a wrong argument count fails at the call, naming the
 * callee as written at the call site; arguments were already evaluated. */
JytValue *jyt_llvm_callable_call_value(JytValue *callable, const char *callee, JytValue **argv, long argc) {
  const char *name = callee ? callee : "";
  if (!callable || callable->kind != JYT_CALLABLE || !callable->as.callable_value) {
    const char *kind = callable ? jyt_shape_kind_name(*callable) : "nil";
    size_t capacity = strlen(name) + strlen(kind) + 64;
    char *message = jyt_xmalloc(capacity);
    snprintf(message, capacity, "attempted to call a non-callable value: `%s` is %s", name, kind);
    jyt_runtime_error(message);
    free(message);
    return jyt_llvm_nil_value();
  }
  long arity = jyt_callable_arity(*callable);
  if (argc != arity && callable->as.callable_value->binding != JYT_CALLABLE_BINDS_BY_DECLARATION) {
    size_t capacity = strlen(name) + 96;
    char *message = jyt_xmalloc(capacity);
    snprintf(message, capacity, "function %s expects %ld arguments", name, arity);
    jyt_runtime_error(message);
    free(message);
    return jyt_llvm_nil_value();
  }
  return jyt_llvm_callable_invoke(callable, argv, argc);
}

static JytValue *jyt_callable_invoke_unpacked_guarded(JytValue *callable, JytValue **unpacked, long pos_count) {
  int contained = jyt_thread_errors.recovery != NULL;
  JytRuntimeRecovery recovery;
  if (contained) {
    jyt_runtime_owner_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
      jyt_runtime_recovery_pop(&recovery, 1);
      for (long i = 0; i < pos_count; ++i) jyt_llvm_release_value_ptr(unpacked[i]);
      free(unpacked);
      jyt_runtime_recovery_resume_outer();
      return jyt_llvm_nil_value();
    }
  }
  JytValue *result = jyt_llvm_callable_invoke(callable, unpacked, pos_count);
  if (contained) jyt_runtime_owner_recovery_pop(&recovery);
  for (long i = 0; i < pos_count; ++i) jyt_llvm_release_value_ptr(unpacked[i]);
  free(unpacked);
  return result;
}

JytValue *jyt_llvm_callable_call_packed_value(JytValue *callable, const char *callee, JytValue *positional_box,
                                              JytValue *named_box) {
  const char *name = callee ? callee : "";
  if (!callable || callable->kind != JYT_CALLABLE || !callable->as.callable_value) {
    const char *kind = callable ? jyt_shape_kind_name(*callable) : "nil";
    size_t capacity = strlen(name) + strlen(kind) + 64;
    char *message = jyt_xmalloc(capacity);
    snprintf(message, capacity, "attempted to call a non-callable value: `%s` is %s", name, kind);
    jyt_runtime_error(message);
    free(message);
    return jyt_llvm_nil_value();
  }
  JytCallable *definition = callable->as.callable_value;
  long bound = jyt_callable_bound_count(*callable);
  const JytJsonArray *pos_arr =
      (positional_box && positional_box->kind == JYT_ARRAY) ? positional_box->as.array_value : NULL;
  const JytJsonObject *kw_obj = (named_box && named_box->kind == JYT_JSON) ? named_box->as.json_value : NULL;
  long pos_count = pos_arr ? (long)pos_arr->count : 0;
  long kw_count = kw_obj ? (long)kw_obj->count : 0;
  if (definition->binding == JYT_CALLABLE_BINDS_BY_DECLARATION) {
    if (!definition->entry || definition->arity != 2 || bound < 0 || pos_count < 0 ||
        (size_t)(bound + pos_count) > SIZE_MAX / sizeof(JytValue)) {
      jyt_runtime_error("invalid compiled callable binding entry");
      return jyt_llvm_nil_value();
    }
    JytValue positional;
    if (bound == 0 && positional_box && positional_box->kind == JYT_ARRAY) {
      positional = jyt_value_clone(*positional_box);
    } else {
      long total = bound + pos_count;
      JytValue *items = jyt_xmalloc((size_t)(total > 0 ? total : 1) * sizeof(JytValue));
      for (long i = 0; i < bound; ++i) items[i] = jyt_callable_bound_at(*callable, i);
      for (long i = 0; i < pos_count; ++i) items[bound + i] = jyt_value_clone(jyt_json_array_get_elem(pos_arr, (size_t)i));
      positional = jyt_json_array_new_values((size_t)total, items);
      free(items);
    }
    JytValue named = (named_box && named_box->kind == JYT_JSON) ? jyt_value_clone(*named_box) : jyt_json_empty_object();
    return jyt_callable_enter_packed_owned(definition, positional, named);
  }
  if (kw_count > 0) {
    const char *bad_key = jyt_json_key_at(kw_obj, 0);
    if (!bad_key) bad_key = "";
    size_t capacity = strlen(bad_key) + 64;
    char *message = jyt_xmalloc(capacity);
    snprintf(message, capacity, "the called function has no keyword parameter %s", bad_key);
    jyt_runtime_error_take_range(JYT_FAILURE_NATIVE, message, strlen(message));
    return jyt_llvm_nil_value();
  }
  if (pos_count != definition->arity) {
    long expected_pos = definition->arity;
    if (pos_count > definition->arity) {
      char message[128];
      snprintf(message, sizeof(message), "too many arguments: the called function takes %ld positional argument%s",
               expected_pos, expected_pos == 1 ? "" : "s");
      jyt_runtime_error(message);
    } else {
      size_t capacity = strlen(name) + 96;
      char *message = jyt_xmalloc(capacity);
      snprintf(message, capacity, "function %s expects %ld arguments", name, expected_pos);
      jyt_runtime_error_take_range(JYT_FAILURE_NATIVE, message, strlen(message));
    }
    return jyt_llvm_nil_value();
  }
  JytValue **unpacked = pos_count > 0 ? jyt_xmalloc((size_t)pos_count * sizeof(*unpacked)) : NULL;
  for (long i = 0; i < pos_count; ++i) {
    unpacked[i] = jyt_llvm_box_value(jyt_value_clone(jyt_json_array_get_elem(pos_arr, (size_t)i)));
  }
  return jyt_callable_invoke_unpacked_guarded(callable, unpacked, pos_count);
}

JytValue *jyt_llvm_actor_definition_value(const char *name, int64_t arity, JytRecordActorStepFn step, int64_t state_count) {
  return jyt_llvm_box_value(jyt_actor_definition_direct(name ? name : "", (long)arity, step, state_count));
}

JytValue *jyt_llvm_callable_bind_value(JytValue *callable, JytValue *bound_value) {
  JytValue c = callable ? jyt_value_clone(*callable) : jyt_nil();
  JytValue b = bound_value ? jyt_value_clone(*bound_value) : jyt_nil();
  return jyt_llvm_box_value(jyt_callable_bind(c, b));
}


JYT_RT_INTERNAL void jyt_rt_non_callable_error(JytValue *value) {
  char message[192];
  const char *got;
  if (!value) got = "nothing (null argument)";
  else if (value->kind == JYT_CALLABLE) got = "a callable with no backing definition";
  else got = jyt_shape_kind_name(*value);
  snprintf(message, sizeof(message),
           "attempted to call a non-callable value, received %s", got);
  jyt_runtime_error(message);
}



static const char *jyt_reflection_modules_json_ptr = NULL;
static size_t jyt_reflection_modules_json_len = 0;

void jyt_mir_rt_register_reflection_modules(const char *json, int64_t len) {
  jyt_reflection_modules_json_ptr = json;
  jyt_reflection_modules_json_len = len > 0 ? (size_t)len : 0;
}

JytValue *jyt_llvm_reflection_modules_json_value(void) {
  if (!jyt_reflection_modules_json_ptr || jyt_reflection_modules_json_len == 0) {
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(jyt_string_from_range(jyt_reflection_modules_json_ptr, jyt_reflection_modules_json_len));
}

JytValue *jyt_llvm_reflection_function_value(JytValue *callable) { return jyt_llvm_box_value(jyt_reflection_function_builtin(callable ? jyt_value_clone(*callable) : jyt_nil())); }
JytValue *jyt_llvm_reflection_arity_value(JytValue *callable) { return jyt_llvm_box_value(jyt_reflection_arity_builtin(callable ? jyt_value_clone(*callable) : jyt_nil())); }
JytValue *jyt_llvm_reflection_source_value(JytValue *callable) { return jyt_llvm_box_value(jyt_reflection_source_builtin(callable ? jyt_value_clone(*callable) : jyt_nil())); }
JytValue *jyt_llvm_reflection_source_location_value(JytValue *callable) { return jyt_llvm_box_value(jyt_reflection_source_location_builtin(callable ? jyt_value_clone(*callable) : jyt_nil())); }
JytValue *jyt_llvm_reflection_function_name_value(JytValue *callable) { return jyt_llvm_box_value(jyt_reflection_function_name_builtin(callable ? jyt_value_clone(*callable) : jyt_nil())); }
JytValue *jyt_llvm_eval_available_value(void) { return jyt_llvm_box_value(jyt_eval_available_builtin()); }
JytValue *jyt_llvm_eval_callable_value(JytValue *source) { return jyt_llvm_box_value(jyt_eval_callable_builtin(source ? jyt_value_clone(*source) : jyt_nil())); }
JytValue *jyt_llvm_eval_expression_value(JytValue *source) { return jyt_llvm_box_value(jyt_eval_expression_builtin(source ? jyt_value_clone(*source) : jyt_nil())); }
JytValue *jyt_llvm_eval_into_session_value(JytValue *source) { return jyt_llvm_box_value(jyt_eval_into_session_builtin(source ? jyt_value_clone(*source) : jyt_nil())); }


