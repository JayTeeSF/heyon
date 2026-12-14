// SPDX-License-Identifier: Apache-2.0
/* ----------------------------------------------------------------------------
 * Array <-> Tensor conversion helpers (unboxed JYT_ARRAY_REPR_F64/I64 fast paths)
 * ---------------------------------------------------------------------------- */

static int jyt_tensor_flatten_array_rec(const JytValue *val, uint8_t dtype, void *dst, size_t *cursor, size_t cap) {
  if (!val) return 0;
  if (((uintptr_t)val & 1u) != 0u || val->kind == JYT_INT || val->kind == JYT_FLOAT) {
    if (*cursor >= cap) return 0;
    if (dtype == JYT_TENSOR_I64) {
      int64_t iv = 0;
      if (!jyt_tensor_extract_i64(val, &iv)) return 0;
      ((int64_t *)dst)[(*cursor)++] = iv;
    } else {
      double dv = 0.0;
      if (!jyt_tensor_extract_number_f64(val, &dv)) return 0;
      if (dtype == JYT_TENSOR_F32) ((float *)dst)[(*cursor)++] = (float)dv;
      else if (dtype == JYT_TENSOR_F16) ((uint16_t *)dst)[(*cursor)++] = jyt_f32_to_f16((float)dv);
      else if (dtype == JYT_TENSOR_BF16) ((uint16_t *)dst)[(*cursor)++] = jyt_f32_to_bf16((float)dv);
      else ((double *)dst)[(*cursor)++] = dv;
    }
    return 1;
  }
  if (val->kind != JYT_ARRAY || !val->as.array_value) return 0;
  JytJsonArray *arr = val->as.array_value;
  JytArrayRepr repr = jyt_json_array_repr(arr);
  size_t n = arr->count;
  if (n == 0) return 1;
  if (repr == JYT_ARRAY_REPR_F64) {
    if (*cursor + n > cap) return 0;
    const double *src = arr->storage.f64_items;
    if (dtype == JYT_TENSOR_F64) {
      memcpy((double *)dst + *cursor, src, n * sizeof(double));
    } else if (dtype == JYT_TENSOR_F32) {
      float *out = (float *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (float)src[i];
    } else if (dtype == JYT_TENSOR_F16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = jyt_f32_to_f16((float)src[i]);
    } else if (dtype == JYT_TENSOR_BF16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = jyt_f32_to_bf16((float)src[i]);
    } else {
      int64_t *out = (int64_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (int64_t)src[i];
    }
    *cursor += n;
    return 1;
  }
  if (repr == JYT_ARRAY_REPR_I64) {
    if (*cursor + n > cap) return 0;
    const int64_t *src = arr->storage.i64_items;
    if (dtype == JYT_TENSOR_I64) {
      memcpy((int64_t *)dst + *cursor, src, n * sizeof(int64_t));
    } else if (dtype == JYT_TENSOR_F64) {
      double *out = (double *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (double)src[i];
    } else if (dtype == JYT_TENSOR_F16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = jyt_f32_to_f16((float)src[i]);
    } else if (dtype == JYT_TENSOR_BF16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = jyt_f32_to_bf16((float)src[i]);
    } else {
      float *out = (float *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (float)src[i];
    }
    *cursor += n;
    return 1;
  }
  if (repr == JYT_ARRAY_REPR_BOXED) {
    for (size_t i = 0; i < n; i++) {
      if (!jyt_tensor_flatten_array_rec(&arr->storage.items[i], dtype, dst, cursor, cap)) return 0;
    }
    return 1;
  }
  return 0;
}

static int jyt_tensor_infer_shape_rec(const JytValue *val, uint8_t *ndim, int64_t *shape) {
  if (!val || ((uintptr_t)val & 1u) != 0u || val->kind != JYT_ARRAY || !val->as.array_value) {
    return 1;
  }
  if (*ndim >= JYT_TENSOR_MAX_DIMS) return 0;
  JytJsonArray *arr = val->as.array_value;
  shape[*ndim] = (int64_t)arr->count;
  (*ndim)++;
  if (arr->count > 0 && jyt_json_array_repr(arr) == JYT_ARRAY_REPR_BOXED) {
    const JytValue *first = &arr->storage.items[0];
    if (first->kind == JYT_ARRAY) {
      return jyt_tensor_infer_shape_rec(first, ndim, shape);
    }
  }
  return 1;
}

static JytValue jyt_tensor_to_array_rec(const JytTensor *t, uint8_t dim, size_t base_off) {
  if (dim == t->ndim) {
    if (t->dtype == JYT_TENSOR_I64) return jyt_int((long)((const int64_t *)t->storage->data)[base_off]);
    return jyt_float(jyt_tensor_read_elem_f64(t, base_off));
  }
  int64_t n = t->shape[dim];
  int64_t stride = t->strides[dim];
  JytJsonArray *arr = jyt_json_array_new();
  if (dim + 1 == t->ndim) {
    if (n > 0) {
      if (t->dtype == JYT_TENSOR_I64) {
        jyt_json_array_resize_storage(arr, (size_t)n, JYT_ARRAY_REPR_I64);
        int64_t *dst = arr->storage.i64_items;
        const int64_t *src = (const int64_t *)t->storage->data;
        if (stride == 1) memcpy(dst, src + base_off, (size_t)n * sizeof(int64_t));
        else for (int64_t i = 0; i < n; i++) dst[i] = src[(size_t)((int64_t)base_off + i * stride)];
        arr->count = (size_t)n;
      } else {
        jyt_json_array_resize_storage(arr, (size_t)n, JYT_ARRAY_REPR_F64);
        double *dst = arr->storage.f64_items;
        if (t->dtype == JYT_TENSOR_F64 && stride == 1) {
          memcpy(dst, (const double *)t->storage->data + base_off, (size_t)n * sizeof(double));
        } else if (t->dtype == JYT_TENSOR_F32 && stride == 1) {
          const float *src = (const float *)t->storage->data + base_off;
          for (int64_t i = 0; i < n; i++) dst[i] = (double)src[i];
        } else {
          for (int64_t i = 0; i < n; i++) dst[i] = jyt_tensor_read_elem_f64(t, (size_t)((int64_t)base_off + i * stride));
        }
        arr->count = (size_t)n;
      }
    }
    return jyt_json_array_value_take(arr);
  }
  for (int64_t i = 0; i < n; i++) {
    jyt_json_array_append_take(arr, jyt_tensor_to_array_rec(t, (uint8_t)(dim + 1), (size_t)((int64_t)base_off + i * stride)));
  }
  return jyt_json_array_value_take(arr);
}

/* ----------------------------------------------------------------------------
 * Exported jyt_llvm_tensor_* extern API (callable from stdlib/Tensor.hey)
 * ---------------------------------------------------------------------------- */

JytValue *jyt_llvm_tensor_devices_value(void) {
  jyt_tensor_ensure_ops();
  jyt_tensor_backends_ensure();
  JytJsonArray *arr = jyt_json_array_new();

  JytJsonObject *cpu = jyt_json_object_new();
  jyt_json_object_set_take(cpu, "id", jyt_string("cpu"));
  jyt_json_object_set_take(cpu, "backend", jyt_string(jyt_tb.accelerate_available ? "accelerate_amx" : (jyt_tb.openblas_available ? "openblas" : "cpu_c11")));
  jyt_json_object_set_take(cpu, "available", jyt_bool(1));
  jyt_json_object_set_take(cpu, "unified_memory", jyt_bool(jyt_tb.unified_memory));
  jyt_json_array_append_take(arr, jyt_json_value_take(cpu));

  if (jyt_tb.metal_available) {
    JytJsonObject *m = jyt_json_object_new();
    jyt_json_object_set_take(m, "id", jyt_string("metal"));
    jyt_json_object_set_take(m, "name", jyt_string(jyt_tb.gpu_name));
    jyt_json_object_set_take(m, "backend", jyt_string("metal_mps"));
    jyt_json_object_set_take(m, "available", jyt_bool(1));
    jyt_json_object_set_take(m, "unified_memory", jyt_bool(jyt_tb.unified_memory));
    jyt_json_object_set_take(m, "memory_bytes", jyt_int((long)jyt_tb.gpu_memory_bytes));
    jyt_json_array_append_take(arr, jyt_json_value_take(m));
  }
  if (jyt_tb.cuda_available) {
    JytJsonObject *c = jyt_json_object_new();
    jyt_json_object_set_take(c, "id", jyt_string("cuda"));
    jyt_json_object_set_take(c, "name", jyt_string(jyt_tb.gpu_name));
    jyt_json_object_set_take(c, "backend", jyt_string("cuda_cublas"));
    jyt_json_object_set_take(c, "available", jyt_bool(1));
    jyt_json_object_set_take(c, "unified_memory", jyt_bool(0));
    jyt_json_array_append_take(arr, jyt_json_value_take(c));
  }
  if (jyt_tb.vulkan_available) {
    JytJsonObject *vk = jyt_json_object_new();
    jyt_json_object_set_take(vk, "id", jyt_string("vulkan"));
    jyt_json_object_set_take(vk, "backend", jyt_string("vulkan"));
    jyt_json_object_set_take(vk, "available", jyt_bool(1));
    jyt_json_array_append_take(arr, jyt_json_value_take(vk));
  }
  return jyt_llvm_box_value(jyt_json_array_value_take(arr));
}

JytValue *jyt_llvm_tensor_device_info_value(void) {
  jyt_tensor_ensure_ops();
  jyt_tensor_backends_ensure();
  JytJsonObject *obj = jyt_json_object_new();
  jyt_json_object_set_take(obj, "default_device", jyt_string("auto"));
  jyt_json_object_set_take(obj, "cpu_backend", jyt_string(jyt_tb.accelerate_available ? "accelerate_amx" : (jyt_tb.openblas_available ? "openblas" : "cpu_c11")));
  jyt_json_object_set_take(obj, "gpu_backend", jyt_string(jyt_tb.metal_available ? "metal_mps" : (jyt_tb.cuda_available ? "cuda_cublas" : (jyt_tb.vulkan_available ? "vulkan" : "none"))));
  jyt_json_object_set_take(obj, "gpu_available", jyt_bool(jyt_tensor_gpu_available()));
  jyt_json_object_set_take(obj, "accelerate_available", jyt_bool(jyt_tb.accelerate_available));
  jyt_json_object_set_take(obj, "openblas_available", jyt_bool(jyt_tb.openblas_available));
  jyt_json_object_set_take(obj, "metal_available", jyt_bool(jyt_tb.metal_available));
  jyt_json_object_set_take(obj, "mpsgraph_available", jyt_bool(jyt_tb.mpsgraph_available));
  jyt_json_object_set_take(obj, "metal_compute_available", jyt_bool(jyt_tb.metal_available ? 1 : 0));
  jyt_json_object_set_take(obj, "cuda_available", jyt_bool(jyt_tb.cuda_available));
  jyt_json_object_set_take(obj, "vulkan_available", jyt_bool(jyt_tb.vulkan_available));
  jyt_json_object_set_take(obj, "unified_memory", jyt_bool(jyt_tb.unified_memory));
  jyt_json_object_set_take(obj, "gpu_name", jyt_string(jyt_tb.gpu_name));
  jyt_json_object_set_take(obj, "gpu_memory_bytes", jyt_int((long)jyt_tb.gpu_memory_bytes));
  jyt_json_object_set_take(obj, "last_backend", jyt_string(jyt_tensor_last_backend ? jyt_tensor_last_backend : "none"));
  jyt_json_object_set_take(obj, "last_fallback_reason", jyt_string(jyt_tensor_last_fallback_reason ? jyt_tensor_last_fallback_reason : ""));
  jyt_json_object_set_take(obj, "last_policy_reason", jyt_string(jyt_tensor_last_policy_reason ? jyt_tensor_last_policy_reason : ""));
  jyt_json_object_set_take(obj, "last_dtype", jyt_string(jyt_tensor_last_dtype ? jyt_tensor_last_dtype : "none"));
  jyt_json_object_set_take(obj, "last_device_requested", jyt_string(jyt_tensor_last_device_req ? jyt_tensor_last_device_req : "none"));
  jyt_json_object_set_take(obj, "last_setup_us", jyt_float(jyt_tensor_last_setup_us));
  jyt_json_object_set_take(obj, "last_convert_us", jyt_float(jyt_tensor_last_convert_us));
  jyt_json_object_set_take(obj, "last_sync_us", jyt_float(jyt_tensor_last_sync_us));
  return jyt_llvm_box_value(jyt_json_value_take(obj));
}

JytValue *jyt_llvm_tensor_last_backend_value(void) {
  jyt_tensor_ensure_ops();
  return jyt_llvm_box_value(jyt_string(jyt_tensor_last_backend ? jyt_tensor_last_backend : "none"));
}

JytValue *jyt_llvm_tensor_zeros_value(JytValue *shape_v, JytValue *dtype_v, JytValue *dev_v) {
  jyt_tensor_ensure_ops();
  uint8_t ndim = 0, dtype = JYT_TENSOR_F64, dev = JYT_TENSOR_DEV_AUTO;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  if (!jyt_tensor_parse_shape(shape_v, &ndim, shape)) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_parse_dtype(dtype_v, &dtype)) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_parse_device(dev_v, &dev)) return jyt_llvm_box_value(jyt_nil());
  JytTensor *t = jyt_tensor_alloc_new(ndim, shape, dtype, dev, 1);
  return jyt_llvm_box_value(jyt_tensor_value_take(t));
}

JytValue *jyt_llvm_tensor_full_value(JytValue *shape_v, double fill_val, JytValue *dtype_v, JytValue *dev_v) {
  jyt_tensor_ensure_ops();
  if (!isfinite(fill_val)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.full: non-finite fill value");
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t ndim = 0, dtype = JYT_TENSOR_F64, dev = JYT_TENSOR_DEV_AUTO;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  if (!jyt_tensor_parse_shape(shape_v, &ndim, shape)) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_parse_dtype(dtype_v, &dtype)) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_parse_device(dev_v, &dev)) return jyt_llvm_box_value(jyt_nil());
  JytTensor *t = jyt_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (dtype == JYT_TENSOR_F32) {
    float fv = (float)fill_val;
    float *p = (float *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = fv;
  } else if (dtype == JYT_TENSOR_F64) {
    double *p = (double *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = fill_val;
  } else if (dtype == JYT_TENSOR_F16) {
    uint16_t hv = jyt_f32_to_f16((float)fill_val);
    uint16_t *p = (uint16_t *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = hv;
  } else if (dtype == JYT_TENSOR_BF16) {
    uint16_t bv = jyt_f32_to_bf16((float)fill_val);
    uint16_t *p = (uint16_t *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = bv;
  } else {
    int64_t iv = (int64_t)fill_val;
    int64_t *p = (int64_t *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = iv;
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(t));
}

JytValue *jyt_llvm_tensor_from_array_value(JytValue *data_v, JytValue *shape_v, JytValue *dtype_v, JytValue *dev_v) {
  jyt_tensor_ensure_ops();
  uint8_t dtype = JYT_TENSOR_F64, dev = JYT_TENSOR_DEV_AUTO;
  if (!jyt_tensor_parse_dtype(dtype_v, &dtype)) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_parse_device(dev_v, &dev)) return jyt_llvm_box_value(jyt_nil());

  uint8_t ndim = 0;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  if (shape_v && ((uintptr_t)shape_v & 1u) == 0u && shape_v->kind != JYT_NIL) {
    if (!jyt_tensor_parse_shape(shape_v, &ndim, shape)) return jyt_llvm_box_value(jyt_nil());
  } else {
    if (!jyt_tensor_infer_shape_rec(data_v, &ndim, shape)) {
      jyt_runtime_error("tensor.from_array: could not infer shape from nested array");
      return jyt_llvm_box_value(jyt_nil());
    }
  }
  JytTensor *t = jyt_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) return jyt_llvm_box_value(jyt_nil());
  size_t cursor = 0;
  if (t->numel > 0) {
    if (!jyt_tensor_flatten_array_rec(data_v, dtype, t->storage->data, &cursor, t->numel) || cursor != t->numel) {
      jyt_tensor_release(t);
      jyt_runtime_error("tensor.from_array: element count does not match shape or contains non-numeric values");
      return jyt_llvm_box_value(jyt_nil());
    }
  }
  if (!jyt_tensor_check_finite_buffer(t)) {
    jyt_tensor_release(t);
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(t));
}

/* ----------------------------------------------------------------------------
 * Direct Result-returning binary & JSON Tensor loaders (v0.1.7)
 * ---------------------------------------------------------------------------- */

static int jyt_tensor_try_parse_shape(JytValue *shape_val, uint8_t *ndim_out, int64_t *shape_out,
                                      size_t *numel_out, const char **err_code, char *err_msg, size_t err_cap) {
  if (!shape_val || ((uintptr_t)shape_val & 1u) != 0u || shape_val->kind != JYT_ARRAY || !shape_val->as.array_value) {
    *err_code = "tensor_invalid_shape";
    snprintf(err_msg, err_cap, "%s", "tensor: shape must be an Array of non-negative integers");
    return 0;
  }
  JytJsonArray *arr = shape_val->as.array_value;
  if (arr->count > JYT_TENSOR_MAX_DIMS) {
    *err_code = "tensor_invalid_shape";
    snprintf(err_msg, err_cap, "%s", "tensor: shape rank exceeds maximum (32)");
    return 0;
  }
  JytArrayRepr repr = jyt_json_array_repr(arr);
  for (size_t i = 0; i < arr->count; i++) {
    int64_t d = 0;
    if (repr == JYT_ARRAY_REPR_I64) {
      d = arr->storage.i64_items[i];
    } else if (repr == JYT_ARRAY_REPR_BOXED) {
      JytValue elem = arr->storage.items[i];
      if (elem.kind != JYT_INT) {
        *err_code = "tensor_invalid_shape";
        snprintf(err_msg, err_cap, "%s", "tensor: shape elements must be integers");
        return 0;
      }
      d = (int64_t)elem.as.int_value;
    } else {
      *err_code = "tensor_invalid_shape";
      snprintf(err_msg, err_cap, "%s", "tensor: shape elements must be integers");
      return 0;
    }
    if (d < 0) {
      *err_code = "tensor_invalid_shape";
      snprintf(err_msg, err_cap, "%s", "tensor: shape dimensions must be non-negative");
      return 0;
    }
    shape_out[i] = d;
  }
  *ndim_out = (uint8_t)arr->count;
  int64_t strides[JYT_TENSOR_MAX_DIMS];
  if (!jyt_tensor_compute_row_major_strides(*ndim_out, shape_out, strides, numel_out)) {
    *err_code = "tensor_invalid_shape";
    snprintf(err_msg, err_cap, "%s", "tensor: shape element count overflows size_t");
    return 0;
  }
  return 1;
}

static int jyt_tensor_try_parse_dense_dtype(const JytValue *v, uint8_t *out,
                                            const char **err_code, char *err_msg, size_t err_cap) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == JYT_NIL) {
    *out = JYT_TENSOR_F64;
    return 1;
  }
  if (v->kind != JYT_STRING) {
    *err_code = "tensor_invalid_dtype";
    snprintf(err_msg, err_cap, "%s", "tensor: dtype must be a String ('f64', 'f32', 'i64', 'f16', or 'bf16')");
    return 0;
  }
  const char *s = jyt_string_value_data(v);
  size_t n = jyt_string_value_length(v);
  if (n == 3 && memcmp(s, "f64", 3) == 0) { *out = JYT_TENSOR_F64; return 1; }
  if (n == 3 && memcmp(s, "f32", 3) == 0) { *out = JYT_TENSOR_F32; return 1; }
  if (n == 3 && memcmp(s, "i64", 3) == 0) { *out = JYT_TENSOR_I64; return 1; }
  if (n == 3 && memcmp(s, "f16", 3) == 0) { *out = JYT_TENSOR_F16; return 1; }
  if (n == 4 && memcmp(s, "bf16", 4) == 0) { *out = JYT_TENSOR_BF16; return 1; }
  *err_code = "tensor_invalid_dtype";
  snprintf(err_msg, err_cap, "%s", "tensor: unsupported dense dtype (expected 'f64', 'f32', 'i64', 'f16', or 'bf16')");
  return 0;
}

static int jyt_tensor_try_parse_device(const JytValue *v, uint8_t *out,
                                       const char **err_code, char *err_msg, size_t err_cap) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == JYT_NIL) {
    *out = JYT_TENSOR_DEV_AUTO;
    return 1;
  }
  if (v->kind != JYT_STRING) {
    *err_code = "tensor_invalid_device";
    snprintf(err_msg, err_cap, "%s", "tensor: device must be a String ('auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
    return 0;
  }
  const char *s = jyt_string_value_data(v);
  size_t n = jyt_string_value_length(v);
  if (n == 4 && memcmp(s, "auto", 4) == 0) { *out = JYT_TENSOR_DEV_AUTO; return 1; }
  if (n == 3 && memcmp(s, "cpu", 3) == 0) { *out = JYT_TENSOR_DEV_CPU; return 1; }
  if (n == 6 && memcmp(s, "scalar", 6) == 0) { *out = JYT_TENSOR_DEV_SCALAR; return 1; }
  if ((n == 3 && memcmp(s, "gpu", 3) == 0) ||
      (n == 5 && memcmp(s, "metal", 5) == 0) ||
      (n == 4 && memcmp(s, "cuda", 4) == 0)) {
    jyt_tensor_backends_ensure();
    if (n == 5 && memcmp(s, "metal", 5) == 0 && !jyt_tb.metal_available) {
      *err_code = "tensor_device_unavailable";
      snprintf(err_msg, err_cap, "%s", "tensor: Device.metal() requested but Metal GPU backend is unavailable on this host");
      return 0;
    }
    if (n == 4 && memcmp(s, "cuda", 4) == 0 && !jyt_tb.cuda_available) {
      *err_code = "tensor_device_unavailable";
      snprintf(err_msg, err_cap, "%s", "tensor: Device.cuda() requested but CUDA GPU backend is unavailable on this host");
      return 0;
    }
    if (!jyt_tensor_gpu_available()) {
      *err_code = "tensor_device_unavailable";
      snprintf(err_msg, err_cap, "%s", "tensor: Device.gpu() requested but no GPU backend (Metal/CUDA) is available on this host");
      return 0;
    }
    *out = JYT_TENSOR_DEV_GPU;
    return 1;
  }
  *err_code = "tensor_invalid_device";
  snprintf(err_msg, err_cap, "%s", "tensor: unknown device (expected 'auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
  return 0;
}

static int jyt_tensor_buffer_is_finite_quiet(const JytTensor *t) {
  if (t->dtype == JYT_TENSOR_I64 || t->numel == 0u) return 1;
  if (t->dtype == JYT_TENSOR_F64) {
    return jyt_tensor_all_finite_f64((const double *)t->storage->data + t->offset, t->numel);
  }
  if (t->dtype == JYT_TENSOR_F32) {
    return jyt_tensor_all_finite_f32((const float *)t->storage->data + t->offset, t->numel);
  }
  if (t->dtype == JYT_TENSOR_F16) {
    return jyt_tensor_all_finite_u16_mask((const uint16_t *)t->storage->data + t->offset, t->numel, 0x7C00u);
  }
  if (t->dtype == JYT_TENSOR_BF16) {
    return jyt_tensor_all_finite_u16_mask((const uint16_t *)t->storage->data + t->offset, t->numel, 0x7F80u);
  }
  return 1;
}

JytValue *jyt_llvm_tensor_from_bytes_value(JytValue *bytes_v, JytValue *shape_v, JytValue *dtype_v, JytValue *dev_v) {
  jyt_tensor_ensure_ops();
  const char *err_code = "tensor_invalid_input";
  char err_msg[256];
  err_msg[0] = '\0';

  if (!bytes_v || ((uintptr_t)bytes_v & 1u) != 0u || bytes_v->kind != JYT_BYTES) {
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_bytes", "tensor.from_bytes: expected Bytes buffer"));
  }
  uint8_t dtype = JYT_TENSOR_F64, dev = JYT_TENSOR_DEV_AUTO, ndim = 0;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  size_t numel = 0u;
  if (!jyt_tensor_try_parse_dense_dtype(dtype_v, &dtype, &err_code, err_msg, sizeof(err_msg))) {
    return jyt_llvm_box_value(jyt_result_error_cstr(err_code, err_msg));
  }
  if (!jyt_tensor_try_parse_device(dev_v, &dev, &err_code, err_msg, sizeof(err_msg))) {
    return jyt_llvm_box_value(jyt_result_error_cstr(err_code, err_msg));
  }
  if (!jyt_tensor_try_parse_shape(shape_v, &ndim, shape, &numel, &err_code, err_msg, sizeof(err_msg))) {
    return jyt_llvm_box_value(jyt_result_error_cstr(err_code, err_msg));
  }

  size_t elem_sz = jyt_tensor_dtype_size(dtype);
  if (elem_sz == 0u || numel > SIZE_MAX / elem_sz) {
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_shape", "tensor.from_bytes: byte size overflows size_t"));
  }
  size_t expected_bytes = numel * elem_sz;
  size_t actual_bytes = jyt_bytes_value_length(bytes_v);
  if (actual_bytes != expected_bytes) {
    snprintf(err_msg, sizeof(err_msg),
             "tensor.from_bytes: expected %zu bytes for shape/dtype '%s', got %zu bytes",
             expected_bytes, jyt_tensor_dtype_name(dtype), actual_bytes);
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_byte_length_mismatch", err_msg));
  }

  JytTensor *t = jyt_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) {
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_alloc_failed", "tensor.from_bytes: allocation failed"));
  }
  if (expected_bytes > 0u) {
    const unsigned char *src = jyt_bytes_value_data(bytes_v);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    unsigned char *dst = (unsigned char *)t->storage->data;
    for (size_t i = 0; i < numel; i++) {
      for (size_t b = 0; b < elem_sz; b++) {
        dst[i * elem_sz + b] = src[i * elem_sz + (elem_sz - 1u - b)];
      }
    }
#else
    memcpy(t->storage->data, src, expected_bytes);
#endif
  }
  if (!jyt_tensor_buffer_is_finite_quiet(t)) {
    jyt_tensor_release(t);
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_non_finite",
                                                    "tensor.from_bytes: buffer contains non-finite value (NaN or Inf)"));
  }
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_tensor_value_take(t)));
}

JytValue *jyt_llvm_tensor_to_bytes_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "to_bytes");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (jyt_tensor_is_quant_dtype(t->dtype)) {
    jyt_runtime_error("tensor.to_bytes does not support quantized dtypes (dequantize first)");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (!jyt_tensor_check_finite_buffer(t)) return jyt_llvm_box_value(jyt_nil());
  size_t elem_sz = jyt_tensor_dtype_size(t->dtype);
  size_t byte_len = t->numel * elem_sz;
  if (byte_len == 0u) {
    return jyt_llvm_box_value(jyt_bytes_from_parts((const unsigned char *)"", 0u));
  }
  JytTensor *contig = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, JYT_TENSOR_DEV_CPU);
  const JytTensor *src_t = contig ? contig : t;
  const unsigned char *src = (const unsigned char *)src_t->storage->data + src_t->offset * elem_sz;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  unsigned char *tmp = (unsigned char *)jyt_xmalloc(byte_len);
  for (size_t i = 0; i < src_t->numel; i++) {
    for (size_t b = 0; b < elem_sz; b++) {
      tmp[i * elem_sz + b] = src[i * elem_sz + (elem_sz - 1u - b)];
    }
  }
  JytValue out = jyt_bytes_from_parts(tmp, byte_len);
  free(tmp);
#else
  JytValue out = jyt_bytes_from_parts(src, byte_len);
#endif
  if (contig) jyt_tensor_release(contig);
  return jyt_llvm_box_value(out);
}

/* Direct typed numeric JSON -> Tensor storage decoder (zero intermediate boxed tree). */
typedef struct {
  const unsigned char *p;
  const unsigned char *end;
  uint8_t dtype;
  void *dst;
  size_t cursor;
  size_t cap;
  const char *err_code;
  const char *err_msg;
} JytTensorJsonDec;

static inline int jyt_tjson_is_ws(unsigned char c) {
  return c <= 32u && (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\v' || c == '\f');
}

static inline int jyt_tjson_is_delim(unsigned char c) {
  return c == ',' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static inline void jyt_tjson_skip_ws(JytTensorJsonDec *d) {
  const unsigned char *p = d->p;
  const unsigned char *end = d->end;
  while (p < end && jyt_tjson_is_ws(*p)) p++;
  d->p = p;
}

static int jyt_tjson_parse_number(JytTensorJsonDec *d) {
  if (d->cursor >= d->cap) {
    d->err_code = "tensor_shape_mismatch";
    d->err_msg = "tensor.from_json: JSON contains more elements than shape capacity";
    return 0;
  }
  const unsigned char *start = d->p;
  const unsigned char *p = start;
  const unsigned char *end = d->end;
  if (p >= end) {
    d->err_code = "tensor_invalid_json";
    d->err_msg = "tensor.from_json: expected JSON number";
    return 0;
  }

  /* Ultra-fast zero pixel / zero scalar path (dominant in sparse matrices & MNIST). */
  if (*p == '0' && (p + 1 == end || jyt_tjson_is_delim(p[1]))) {
    d->p = p + 1;
    size_t idx = d->cursor++;
    if (d->dtype == JYT_TENSOR_F64) ((double *)d->dst)[idx] = 0.0;
    else if (d->dtype == JYT_TENSOR_F32) ((float *)d->dst)[idx] = 0.0f;
    else if (d->dtype == JYT_TENSOR_I64) ((int64_t *)d->dst)[idx] = 0;
    else ((uint16_t *)d->dst)[idx] = 0u;
    return 1;
  }

  int neg = 0;
  if (*p == '-') {
    neg = 1;
    p++;
  }
  if (p >= end) {
    d->err_code = "tensor_invalid_json";
    d->err_msg = "tensor.from_json: bad JSON number";
    return 0;
  }

  uint64_t mantissa = 0u;
  int sig_digits = 0;
  int truncated = 0;
  int is_big_int = 0;

  unsigned char first = *p;
  if (first == '0') {
    p++;
  } else if (first >= '1' && first <= '9') {
    mantissa = (uint64_t)(first - '0');
    sig_digits = 1;
    p++;
    while (p < end && *p >= '0' && *p <= '9') {
      unsigned dig = (unsigned)(*p - '0');
      p++;
      if (sig_digits < 18) {
        mantissa = mantissa * 10u + dig;
        sig_digits++;
      } else {
        is_big_int = 1;
        if (sig_digits == 18) {
          mantissa = mantissa * 10u + dig;
          sig_digits = 19;
        } else {
          truncated = 1;
        }
      }
    }
  } else {
    d->err_code = "tensor_invalid_json";
    d->err_msg = "tensor.from_json: expected numeric JSON element";
    return 0;
  }

  int is_float = 0;
  int frac_exp = 0;
  if (p < end && *p == '.') {
    is_float = 1;
    p++;
    if (p >= end || *p < '0' || *p > '9') {
      d->err_code = "tensor_invalid_json";
      d->err_msg = "tensor.from_json: bad JSON number";
      return 0;
    }
    while (p < end && *p >= '0' && *p <= '9') {
      unsigned dig = (unsigned)(*p - '0');
      p++;
      if (!truncated) {
        if (mantissa == 0u && dig == 0u) {
          if (frac_exp > -100000) frac_exp--;
        } else if (sig_digits < 19) {
          mantissa = mantissa * 10u + dig;
          sig_digits++;
          if (frac_exp > -100000) frac_exp--;
        } else {
          truncated = 1;
        }
      }
    }
  }

  int exp_val = 0;
  int exp_neg = 0;
  if (p < end && (*p == 'e' || *p == 'E')) {
    is_float = 1;
    p++;
    if (p < end && (*p == '+' || *p == '-')) {
      exp_neg = (*p == '-');
      p++;
    }
    if (p >= end || *p < '0' || *p > '9') {
      d->err_code = "tensor_invalid_json";
      d->err_msg = "tensor.from_json: bad JSON number";
      return 0;
    }
    while (p < end && *p >= '0' && *p <= '9') {
      if (exp_val < 10000) exp_val = exp_val * 10 + (int)(*p - '0');
      p++;
    }
  }

  if (p < end && !jyt_tjson_is_delim(*p)) {
    d->err_code = "tensor_invalid_json";
    d->err_msg = "tensor.from_json: bad JSON number";
    return 0;
  }

  if (d->dtype == JYT_TENSOR_I64) {
    if (is_float) {
      d->err_code = "tensor_invalid_json";
      d->err_msg = "tensor.from_json: i64 tensor requires integer JSON elements";
      return 0;
    }
    int64_t iv = 0;
    if (!is_big_int) {
      iv = neg ? -(int64_t)mantissa : (int64_t)mantissa;
    } else {
      JytValue parsed = jyt_nil();
      if (!jyt_bigint_parse_decimal((const char *)start, (size_t)(p - start), &parsed)) {
        d->err_code = "tensor_invalid_json";
        d->err_msg = "tensor.from_json: bad JSON integer";
        return 0;
      }
      if (parsed.kind != JYT_INT) {
        jyt_value_release(parsed);
        d->err_code = "tensor_invalid_json";
        d->err_msg = "tensor.from_json: integer element out of i64 range";
        return 0;
      }
      iv = (int64_t)parsed.as.int_value;
    }
    d->p = p;
    ((int64_t *)d->dst)[d->cursor++] = iv;
    return 1;
  }

  double dv = 0.0;
  if (!is_float && !is_big_int) {
    int64_t iv = neg ? -(int64_t)mantissa : (int64_t)mantissa;
    dv = (double)iv;
  } else if (!truncated && jyt_fast_decimal_to_f64(mantissa, frac_exp + (exp_neg ? -exp_val : exp_val), neg, &dv)) {
    /* Exact IEEE-754 fast path hit. */
  } else {
    size_t tok_len = (size_t)(p - start);
    char stack_buf[128];
    char *copy = (tok_len < sizeof(stack_buf)) ? stack_buf : (char *)jyt_xmalloc(tok_len + 1u);
    memcpy(copy, start, tok_len);
    copy[tok_len] = '\0';
    dv = strtod(copy, NULL);
    if (copy != stack_buf) free(copy);
    if (!isfinite(dv)) {
      d->err_code = "tensor_non_finite";
      d->err_msg = "tensor.from_json: JSON float out of range";
      return 0;
    }
  }

  d->p = p;
  size_t idx = d->cursor++;
  if (d->dtype == JYT_TENSOR_F64) {
    ((double *)d->dst)[idx] = dv;
  } else if (d->dtype == JYT_TENSOR_F32) {
    float fv = (float)dv;
    if (!isfinite(fv)) {
      d->err_code = "tensor_non_finite";
      d->err_msg = "tensor.from_json: float value overflows f32 range";
      return 0;
    }
    ((float *)d->dst)[idx] = fv;
  } else if (d->dtype == JYT_TENSOR_F16) {
    float fv = (float)dv;
    uint16_t hv = jyt_f32_to_f16(fv);
    if ((hv & 0x7C00u) == 0x7C00u) {
      d->err_code = "tensor_non_finite";
      d->err_msg = "tensor.from_json: float value overflows f16 range";
      return 0;
    }
    ((uint16_t *)d->dst)[idx] = hv;
  } else {
    float fv = (float)dv;
    uint16_t bv = jyt_f32_to_bf16(fv);
    if ((bv & 0x7F80u) == 0x7F80u) {
      d->err_code = "tensor_non_finite";
      d->err_msg = "tensor.from_json: float value overflows bf16 range";
      return 0;
    }
    ((uint16_t *)d->dst)[idx] = bv;
  }
  return 1;
}

static int jyt_tjson_parse_rec(JytTensorJsonDec *d, int depth) {
  jyt_tjson_skip_ws(d);
  if (d->p >= d->end) {
    d->err_code = "tensor_invalid_json";
    d->err_msg = "tensor.from_json: unexpected end of JSON input";
    return 0;
  }
  if (*d->p != '[') {
    return jyt_tjson_parse_number(d);
  }
  if (depth > 256) {
    d->err_code = "tensor_invalid_json";
    d->err_msg = "JSON nesting depth exceeds maximum (256)";
    return 0;
  }
  d->p++; /* skip '[' */
  jyt_tjson_skip_ws(d);
  if (d->p < d->end && *d->p == ']') {
    d->p++;
    return 1;
  }
  /* Tight non-recursive inner loop for flat numeric leaf rows (zero per-element recursion). */
  if (d->p < d->end && *d->p != '[') {
    for (;;) {
      const unsigned char *p = d->p;
      const unsigned char *end = d->end;
      if (d->dtype == JYT_TENSOR_F64) {
        double *dst = (double *)d->dst;
        size_t cur = d->cursor;
        size_t cap = d->cap;
        while (p < end && *p == '0' && (p + 1 == end || p[1] == ',' || p[1] == ']')) {
          if (__builtin_expect(cur >= cap, 0)) {
            d->p = p;
            d->cursor = cur;
            d->err_code = "tensor_shape_mismatch";
            d->err_msg = "tensor.from_json: JSON contains more elements than shape capacity";
            return 0;
          }
          dst[cur++] = 0.0;
          p++;
          if (p < end && *p == ',') {
            p++;
            continue;
          }
          if (p < end && *p == ']') {
            d->p = p + 1;
            d->cursor = cur;
            return 1;
          }
          break;
        }
        d->p = p;
        d->cursor = cur;
      }
      jyt_tjson_skip_ws(d);
      if (d->p < d->end && *d->p == ']') {
        d->p++;
        return 1;
      }
      if (d->p < d->end && *d->p == '[') {
        if (!jyt_tjson_parse_rec(d, depth + 1)) return 0;
      } else {
        if (!jyt_tjson_parse_number(d)) return 0;
      }
      jyt_tjson_skip_ws(d);
      if (d->p < d->end && *d->p == ',') {
        d->p++;
        jyt_tjson_skip_ws(d);
        if (d->p < d->end && *d->p == ']') {
          d->p++;
          return 1;
        }
        continue;
      }
      if (d->p < d->end && *d->p == ']') {
        d->p++;
        return 1;
      }
      d->err_code = "tensor_invalid_json";
      d->err_msg = "JSON array items must be separated by ','";
      return 0;
    }
  }
  for (;;) {
    if (!jyt_tjson_parse_rec(d, depth + 1)) return 0;
    jyt_tjson_skip_ws(d);
    if (d->p < d->end && *d->p == ',') {
      d->p++;
      jyt_tjson_skip_ws(d);
      if (d->p < d->end && *d->p == ']') {
        d->p++;
        return 1;
      }
      continue;
    }
    if (d->p < d->end && *d->p == ']') {
      d->p++;
      return 1;
    }
    d->err_code = "tensor_invalid_json";
    d->err_msg = "JSON array items must be separated by ','";
    return 0;
  }
}

/* Structural pre-scan used only when shape is omitted (nil) in Tensor.from_json_with. */
typedef struct {
  const unsigned char *p;
  const unsigned char *end;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  uint8_t dim_seen[JYT_TENSOR_MAX_DIMS];
  uint8_t max_ndim;
  int saw_leaf_depth;
  const char *err_code;
  const char *err_msg;
} JytTensorJsonInfer;

static int jyt_tjson_infer_rec(JytTensorJsonInfer *st, int depth) {
  while (st->p < st->end && jyt_tjson_is_ws(*st->p)) st->p++;
  if (st->p >= st->end) {
    st->err_code = "tensor_invalid_json";
    st->err_msg = "tensor.from_json: unexpected end of JSON input";
    return 0;
  }
  if (*st->p != '[') {
    /* Leaf number token: skip to delimiter. */
    const unsigned char *start = st->p;
    while (st->p < st->end && !jyt_tjson_is_delim(*st->p)) st->p++;
    if (st->p == start) {
      st->err_code = "tensor_invalid_json";
      st->err_msg = "tensor.from_json: expected numeric JSON element";
      return 0;
    }
    if (st->saw_leaf_depth < 0) st->saw_leaf_depth = depth;
    else if (st->saw_leaf_depth != depth) {
      st->err_code = "tensor_shape_mismatch";
      st->err_msg = "tensor.from_json: ragged nested JSON array";
      return 0;
    }
    return 1;
  }
  if (depth >= JYT_TENSOR_MAX_DIMS) {
    st->err_code = "tensor_invalid_shape";
    st->err_msg = "tensor: shape rank exceeds maximum (32)";
    return 0;
  }
  st->p++; /* skip '[' */
  if ((uint8_t)(depth + 1) > st->max_ndim) st->max_ndim = (uint8_t)(depth + 1);
  while (st->p < st->end && jyt_tjson_is_ws(*st->p)) st->p++;
  int64_t count = 0;
  if (st->p < st->end && *st->p == ']') {
    st->p++;
  } else {
    for (;;) {
      if (!jyt_tjson_infer_rec(st, depth + 1)) return 0;
      count++;
      while (st->p < st->end && jyt_tjson_is_ws(*st->p)) st->p++;
      if (st->p < st->end && *st->p == ',') {
        st->p++;
        while (st->p < st->end && jyt_tjson_is_ws(*st->p)) st->p++;
        if (st->p < st->end && *st->p == ']') { st->p++; break; }
        continue;
      }
      if (st->p < st->end && *st->p == ']') { st->p++; break; }
      st->err_code = "tensor_invalid_json";
      st->err_msg = "JSON array items must be separated by ','";
      return 0;
    }
  }
  if (!st->dim_seen[depth]) {
    st->dim_seen[depth] = 1;
    st->shape[depth] = count;
  } else if (st->shape[depth] != count) {
    st->err_code = "tensor_shape_mismatch";
    st->err_msg = "tensor.from_json: ragged nested JSON array";
    return 0;
  }
  return 1;
}

JytValue *jyt_llvm_tensor_from_json_value(JytValue *text_v, JytValue *shape_v, JytValue *dtype_v, JytValue *dev_v) {
  jyt_tensor_ensure_ops();
  const char *err_code = "tensor_invalid_input";
  char err_msg[256];
  err_msg[0] = '\0';

  if (!text_v || ((uintptr_t)text_v & 1u) != 0u || text_v->kind != JYT_STRING) {
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_json", "tensor.from_json: expected JSON String"));
  }
  const char *data = jyt_string_value_data(text_v);
  size_t len = jyt_string_value_length(text_v);
  if (len > 0u && memchr(data, '\0', len) != NULL) {
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_json", "JSON text cannot contain NUL bytes"));
  }

  uint8_t dtype = JYT_TENSOR_F64, dev = JYT_TENSOR_DEV_AUTO, ndim = 0;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  size_t numel = 0u;
  if (!jyt_tensor_try_parse_dense_dtype(dtype_v, &dtype, &err_code, err_msg, sizeof(err_msg))) {
    return jyt_llvm_box_value(jyt_result_error_cstr(err_code, err_msg));
  }
  if (!jyt_tensor_try_parse_device(dev_v, &dev, &err_code, err_msg, sizeof(err_msg))) {
    return jyt_llvm_box_value(jyt_result_error_cstr(err_code, err_msg));
  }
  if (shape_v && ((uintptr_t)shape_v & 1u) == 0u && shape_v->kind != JYT_NIL) {
    if (!jyt_tensor_try_parse_shape(shape_v, &ndim, shape, &numel, &err_code, err_msg, sizeof(err_msg))) {
      return jyt_llvm_box_value(jyt_result_error_cstr(err_code, err_msg));
    }
  } else {
    JytTensorJsonInfer inf;
    memset(&inf, 0, sizeof(inf));
    inf.p = (const unsigned char *)(data ? data : "");
    inf.end = inf.p + len;
    inf.saw_leaf_depth = -1;
    if (!jyt_tjson_infer_rec(&inf, 0)) {
      return jyt_llvm_box_value(jyt_result_error_cstr(inf.err_code ? inf.err_code : "tensor_invalid_json",
                                                      inf.err_msg ? inf.err_msg : "tensor.from_json: invalid JSON"));
    }
    while (inf.p < inf.end && jyt_tjson_is_ws(*inf.p)) inf.p++;
    if (inf.p != inf.end) {
      return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_json", "extra data after JSON value"));
    }
    ndim = inf.max_ndim;
    for (uint8_t i = 0; i < ndim; i++) shape[i] = inf.shape[i];
    int64_t strides[JYT_TENSOR_MAX_DIMS];
    if (!jyt_tensor_compute_row_major_strides(ndim, shape, strides, &numel)) {
      return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_shape", "tensor: shape element count overflows size_t"));
    }
  }

  JytTensor *t = jyt_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) {
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_alloc_failed", "tensor.from_json: allocation failed"));
  }

  JytTensorJsonDec dec;
  dec.p = (const unsigned char *)(data ? data : "");
  dec.end = dec.p + len;
  dec.dtype = dtype;
  dec.dst = t->storage->data;
  dec.cursor = 0u;
  dec.cap = t->numel;
  dec.err_code = NULL;
  dec.err_msg = NULL;

  if (!jyt_tjson_parse_rec(&dec, 0)) {
    jyt_tensor_release(t);
    return jyt_llvm_box_value(jyt_result_error_cstr(dec.err_code ? dec.err_code : "tensor_invalid_json",
                                                    dec.err_msg ? dec.err_msg : "tensor.from_json: invalid JSON"));
  }
  jyt_tjson_skip_ws(&dec);
  if (dec.p != dec.end) {
    jyt_tensor_release(t);
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_invalid_json", "extra data after JSON value"));
  }
  if (dec.cursor != t->numel) {
    jyt_tensor_release(t);
    snprintf(err_msg, sizeof(err_msg), "tensor.from_json: expected %zu numeric elements for shape, got %zu",
             t->numel, dec.cursor);
    return jyt_llvm_box_value(jyt_result_error_cstr("tensor_shape_mismatch", err_msg));
  }
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_tensor_value_take(t)));
}

JytValue *jyt_llvm_tensor_to_array_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "to_array");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_check_finite_buffer(t)) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_to_array_rec(t, 0, t->offset));
}

JytValue *jyt_llvm_tensor_to_flat_array_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "to_flat_array");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_check_finite_buffer(t)) return jyt_llvm_box_value(jyt_nil());
  JytJsonArray *arr = jyt_json_array_new();
  if (t->numel > 0) {
    if (t->dtype == JYT_TENSOR_I64) {
      jyt_json_array_resize_storage(arr, t->numel, JYT_ARRAY_REPR_I64);
      int64_t *dst = arr->storage.i64_items;
      if (t->is_contiguous) memcpy(dst, (const int64_t *)t->storage->data + t->offset, t->numel * sizeof(int64_t));
      else for (size_t i = 0; i < t->numel; i++) dst[i] = jyt_tensor_read_elem_i64(t, jyt_tensor_logical_to_storage_index(t, i));
      arr->count = t->numel;
    } else {
      jyt_json_array_resize_storage(arr, t->numel, JYT_ARRAY_REPR_F64);
      double *dst = arr->storage.f64_items;
      if (t->is_contiguous && t->dtype == JYT_TENSOR_F64) {
        memcpy(dst, (const double *)t->storage->data + t->offset, t->numel * sizeof(double));
      } else {
        for (size_t i = 0; i < t->numel; i++) dst[i] = jyt_tensor_read_elem_f64(t, jyt_tensor_logical_to_storage_index(t, i));
      }
      arr->count = t->numel;
    }
  }
  return jyt_llvm_box_value(jyt_json_array_value_take(arr));
}

JytValue *jyt_llvm_tensor_at_value(JytValue *t_v, JytValue *indices_v) {
  JytTensor *t = jyt_tensor_require(t_v, "at");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  uint8_t ndim = 0;
  int64_t idx[JYT_TENSOR_MAX_DIMS];
  if (!jyt_tensor_parse_shape(indices_v, &ndim, idx) || ndim != t->ndim) {
    jyt_runtime_error("tensor.at: indices rank must match tensor ndim");
    return jyt_llvm_box_value(jyt_nil());
  }
  int64_t off = (int64_t)t->offset;
  for (uint8_t d = 0; d < ndim; d++) {
    if (idx[d] < 0 || idx[d] >= t->shape[d]) {
      jyt_runtime_fail(JYT_FAILURE_INDEX, "tensor.at: index out of bounds");
      return jyt_llvm_box_value(jyt_nil());
    }
    off += idx[d] * t->strides[d];
  }
  if (t->dtype == JYT_TENSOR_I64) return jyt_llvm_box_value(jyt_int((long)((const int64_t *)t->storage->data)[(size_t)off]));
  return jyt_llvm_box_value(jyt_float(jyt_tensor_read_elem_f64(t, (size_t)off)));
}

JytValue *jyt_llvm_tensor_set_at_value(JytValue *t_v, JytValue *indices_v, double val) {
  JytTensor *t = jyt_tensor_require(t_v, "set_at");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (t->dtype != JYT_TENSOR_I64 && !isfinite(val)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.set_at: non-finite Float value");
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t ndim = 0;
  int64_t idx[JYT_TENSOR_MAX_DIMS];
  if (!jyt_tensor_parse_shape(indices_v, &ndim, idx) || ndim != t->ndim) {
    jyt_runtime_error("tensor.set_at: indices rank must match tensor ndim");
    return jyt_llvm_box_value(jyt_nil());
  }
  for (uint8_t d = 0; d < ndim; d++) {
    if (idx[d] < 0 || idx[d] >= t->shape[d]) {
      jyt_runtime_fail(JYT_FAILURE_INDEX, "tensor.set_at: index out of bounds");
      return jyt_llvm_box_value(jyt_nil());
    }
  }
  JytTensor *copy = jyt_tensor_make_contiguous_copy(t, t->dtype, t->device_pref);
  if (!copy) return jyt_llvm_box_value(jyt_nil());
  int64_t off = 0;
  for (uint8_t d = 0; d < ndim; d++) off += idx[d] * copy->strides[d];
  jyt_tensor_write_elem_f64(copy, (size_t)off, val);
  return jyt_llvm_box_value(jyt_tensor_value_take(copy));
}

JytValue *jyt_llvm_tensor_shape_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "shape");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  JytJsonArray *arr = jyt_json_array_new();
  for (uint8_t d = 0; d < t->ndim; d++) jyt_json_array_append_take(arr, jyt_int((long)t->shape[d]));
  return jyt_llvm_box_value(jyt_json_array_value_take(arr));
}

JytValue *jyt_llvm_tensor_strides_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "strides");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  JytJsonArray *arr = jyt_json_array_new();
  for (uint8_t d = 0; d < t->ndim; d++) jyt_json_array_append_take(arr, jyt_int((long)t->strides[d]));
  return jyt_llvm_box_value(jyt_json_array_value_take(arr));
}

JytValue *jyt_llvm_tensor_dtype_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "dtype");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_string(jyt_tensor_dtype_name(t->dtype)));
}

JytValue *jyt_llvm_tensor_device_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "device");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_string(jyt_tensor_device_name(t->device_pref)));
}

int64_t jyt_llvm_tensor_numel_i64(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "numel");
  return t ? (int64_t)t->numel : 0;
}

int64_t jyt_llvm_tensor_ndim_i64(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "ndim");
  return t ? (int64_t)t->ndim : 0;
}

int64_t jyt_llvm_tensor_nbytes_i64(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "nbytes");
  if (!t || !t->storage) return 0;
  return (int64_t)(t->storage->byte_len + t->storage->q_scales_byte_len);
}

JytValue *jyt_llvm_tensor_to_device_value(JytValue *t_v, JytValue *dev_v) {
  JytTensor *t = jyt_tensor_require(t_v, "to_device");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  uint8_t dev = JYT_TENSOR_DEV_AUTO;
  if (!jyt_tensor_parse_device(dev_v, &dev)) return jyt_llvm_box_value(jyt_nil());
  JytTensor *copy = jyt_tensor_make_contiguous_copy(t, t->dtype, dev);
  return jyt_llvm_box_value(jyt_tensor_value_take(copy));
}

JytValue *jyt_llvm_tensor_to_dtype_value(JytValue *t_v, JytValue *dtype_v) {
  JytTensor *t = jyt_tensor_require(t_v, "to_dtype");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  uint8_t dtype = JYT_TENSOR_F64;
  if (!jyt_tensor_parse_dtype(dtype_v, &dtype)) return jyt_llvm_box_value(jyt_nil());
  JytTensor *copy = jyt_tensor_make_contiguous_copy(t, dtype, t->device_pref);
  return jyt_llvm_box_value(jyt_tensor_value_take(copy));
}

/* O(1) Zero-Copy Reshape View (when contiguous). */
JytValue *jyt_llvm_tensor_reshape_value(JytValue *t_v, JytValue *shape_v) {
  JytTensor *t = jyt_tensor_require(t_v, "reshape");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  uint8_t ndim = 0;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  if (!jyt_tensor_parse_shape(shape_v, &ndim, shape)) return jyt_llvm_box_value(jyt_nil());
  int64_t strides[JYT_TENSOR_MAX_DIMS];
  size_t numel = 1u;
  if (!jyt_tensor_compute_row_major_strides(ndim, shape, strides, &numel) || numel != t->numel) {
    jyt_runtime_error("tensor.reshape: new shape element count does not match tensor numel");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *src_contig = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, t->device_pref);
  const JytTensor *base = src_contig ? src_contig : t;
  JytTensor *view = (JytTensor *)jyt_xmalloc(sizeof(JytTensor));
  atomic_init(&view->refs, 1u);
  view->storage = base->storage;
  jyt_tensor_storage_retain(view->storage);
  view->dtype = base->dtype;
  view->device_pref = base->device_pref;
  view->ndim = ndim;
  view->is_contiguous = 1;
  view->offset = base->offset;
  view->numel = numel;
  for (uint8_t i = 0; i < ndim; i++) {
    view->shape[i] = shape[i];
    view->strides[i] = strides[i];
  }
  for (uint8_t i = ndim; i < JYT_TENSOR_MAX_DIMS; i++) { view->shape[i] = 0; view->strides[i] = 0; }
  jyt_tensor_release(src_contig);
  return jyt_llvm_box_value(jyt_tensor_value_take(view));
}

/* O(1) Zero-Copy Transpose View (swaps dim0 and dim1). */
JytValue *jyt_llvm_tensor_transpose_value(JytValue *t_v, int64_t dim0, int64_t dim1) {
  JytTensor *t = jyt_tensor_require(t_v, "transpose");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (t->ndim < 2) {
    jyt_tensor_retain(t);
    return jyt_llvm_box_value(jyt_tensor_value_take(t));
  }
  if (dim0 < 0) dim0 += (int64_t)t->ndim;
  if (dim1 < 0) dim1 += (int64_t)t->ndim;
  if (dim0 < 0 || dim0 >= (int64_t)t->ndim || dim1 < 0 || dim1 >= (int64_t)t->ndim) {
    jyt_runtime_error("tensor.transpose: dimension index out of range");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *view = (JytTensor *)jyt_xmalloc(sizeof(JytTensor));
  atomic_init(&view->refs, 1u);
  view->storage = t->storage;
  jyt_tensor_storage_retain(view->storage);
  view->dtype = t->dtype;
  view->device_pref = t->device_pref;
  view->ndim = t->ndim;
  view->offset = t->offset;
  view->numel = t->numel;
  for (uint8_t i = 0; i < JYT_TENSOR_MAX_DIMS; i++) {
    view->shape[i] = t->shape[i];
    view->strides[i] = t->strides[i];
  }
  int64_t tmp_s = view->shape[dim0]; view->shape[dim0] = view->shape[dim1]; view->shape[dim1] = tmp_s;
  int64_t tmp_st = view->strides[dim0]; view->strides[dim0] = view->strides[dim1]; view->strides[dim1] = tmp_st;
  view->is_contiguous = (uint8_t)jyt_tensor_check_contiguous(view->ndim, view->shape, view->strides);
  return jyt_llvm_box_value(jyt_tensor_value_take(view));
}

JytValue *jyt_llvm_tensor_contiguous_value(JytValue *t_v) {
  JytTensor *t = jyt_tensor_require(t_v, "contiguous");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (t->is_contiguous && t->offset == 0) {
    jyt_tensor_retain(t);
    return jyt_llvm_box_value(jyt_tensor_value_take(t));
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_make_contiguous_copy(t, t->dtype, t->device_pref)));
}

JytValue *jyt_llvm_tensor_matmul_value(JytValue *a_v, JytValue *b_v) {
  JytTensor *a = jyt_tensor_require(a_v, "matmul");
  JytTensor *b = jyt_tensor_require(b_v, "matmul");
  if (!a || !b) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_matmul_core(a, b, 1.0)));
}

JytValue *jyt_llvm_tensor_matmul_pipelined_value(JytValue *a_v, JytValue *b_v, int64_t repeats) {
  JytTensor *a = jyt_tensor_require(a_v, "matmul_pipelined");
  JytTensor *b = jyt_tensor_require(b_v, "matmul_pipelined");
  if (!a || !b) return jyt_llvm_box_value(jyt_nil());
  if (repeats < 1) repeats = 1;
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_matmul_core_ex(a, b, 1.0, (size_t)repeats)));
}

JytValue *jyt_llvm_tensor_add_value(JytValue *a_v, JytValue *b_v) {
  JytTensor *a = jyt_tensor_require(a_v, "add");
  JytTensor *b = jyt_tensor_require(b_v, "add");
  if (!a || !b) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_binop_core(a, b, 0)));
}

JytValue *jyt_llvm_tensor_sub_value(JytValue *a_v, JytValue *b_v) {
  JytTensor *a = jyt_tensor_require(a_v, "sub");
  JytTensor *b = jyt_tensor_require(b_v, "sub");
  if (!a || !b) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_binop_core(a, b, 1)));
}

JytValue *jyt_llvm_tensor_mul_value(JytValue *a_v, JytValue *b_v) {
  JytTensor *a = jyt_tensor_require(a_v, "mul");
  JytTensor *b = jyt_tensor_require(b_v, "mul");
  if (!a || !b) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_binop_core(a, b, 2)));
}

JytValue *jyt_llvm_tensor_scale_value(JytValue *a_v, double scalar) {
  JytTensor *a = jyt_tensor_require(a_v, "scale");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_scale_core(a, scalar)));
}

double jyt_llvm_tensor_sum_f64(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "sum");
  if (!a || a->numel == 0) return 0.0;
  double total = 0.0;
  if (a->is_contiguous) {
    if (a->dtype == JYT_TENSOR_F64) {
      const double *p = (const double *)a->storage->data + a->offset;
#if defined(__APPLE__)
      if (a->device_pref != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_sve_d) {
        jyt_tb.vdsp_sve_d(p, 1, &total, (unsigned long)a->numel);
      } else
#endif
      {
        for (size_t i = 0; i < a->numel; i++) total += p[i];
      }
    } else if (a->dtype == JYT_TENSOR_F32) {
      const float *p = (const float *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)p[i];
    } else if (a->dtype == JYT_TENSOR_F16) {
      const uint16_t *p = (const uint16_t *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)jyt_f16_to_f32(p[i]);
    } else if (a->dtype == JYT_TENSOR_BF16) {
      const uint16_t *p = (const uint16_t *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)jyt_bf16_to_f32(p[i]);
    } else {
      const int64_t *p = (const int64_t *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)p[i];
    }
  } else {
    for (size_t i = 0; i < a->numel; i++) {
      total += jyt_tensor_read_elem_f64(a, jyt_tensor_logical_to_storage_index(a, i));
    }
  }
  if (!isfinite(total)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.sum produced infinity or NaN");
    return 0.0;
  }
  return total;
}

double jyt_llvm_tensor_mean_f64(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "mean");
  if (!a || a->numel == 0) return 0.0;
  return jyt_llvm_tensor_sum_f64(a_v) / (double)a->numel;
}

double jyt_llvm_tensor_max_abs_diff_f64(JytValue *a_v, JytValue *b_v) {
  JytTensor *a = jyt_tensor_require(a_v, "max_abs_diff");
  JytTensor *b = jyt_tensor_require(b_v, "max_abs_diff");
  if (!a || !b) return 0.0;
  if (!jyt_tensor_same_shape(a, b)) {
    jyt_runtime_error("tensor.max_abs_diff: shape mismatch");
    return 0.0;
  }
  double best = 0.0;
  for (size_t i = 0; i < a->numel; i++) {
    double va = jyt_tensor_read_elem_f64(a, jyt_tensor_logical_to_storage_index(a, i));
    double vb = jyt_tensor_read_elem_f64(b, jyt_tensor_logical_to_storage_index(b, i));
    double d = fabs(va - vb);
    if (d > best) best = d;
  }
  return best;
}

JytValue *jyt_llvm_tensor_relu_value(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "relu");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_relu_core_dev(a, JYT_TENSOR_DEV_AUTO)));
}

JytValue *jyt_llvm_tensor_relu_backward_value(JytValue *grad_v, JytValue *x_v) {
  JytTensor *g = jyt_tensor_require(grad_v, "relu_backward");
  JytTensor *x = jyt_tensor_require(x_v, "relu_backward");
  if (!g || !x) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(g, x) || g->dtype != x->dtype) {
    jyt_runtime_error("tensor.relu_backward: shape/dtype mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  for (size_t i = 0; i < g->numel; i++) {
    double xv = jyt_tensor_read_elem_f64(x, jyt_tensor_logical_to_storage_index(x, i));
    double gv = jyt_tensor_read_elem_f64(g, jyt_tensor_logical_to_storage_index(g, i));
    double r = (xv > 0.0) ? gv : 0.0;
    if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[i] = (float)r;
    else if (out->dtype == JYT_TENSOR_F64) ((double *)out->storage->data)[i] = r;
    else ((int64_t *)out->storage->data)[i] = (int64_t)r;
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_gelu_value(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "gelu");
  if (!a || a->dtype == JYT_TENSOR_I64) {
    if (a) jyt_runtime_error("tensor.gelu expects a floating-point tensor");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  const double c0 = 0.7978845608028654; /* sqrt(2/pi) */
  const double c1 = 0.044715;
  for (size_t i = 0; i < a->numel; i++) {
    double x = jyt_tensor_read_elem_f64(a, jyt_tensor_logical_to_storage_index(a, i));
    double u = c0 * (x + c1 * x * x * x);
    double y = 0.5 * x * (1.0 + tanh(u));
    jyt_tensor_write_elem_f64(out, i, y);
  }
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_gelu_backward_value(JytValue *grad_v, JytValue *x_v) {
  JytTensor *g = jyt_tensor_require(grad_v, "gelu_backward");
  JytTensor *x = jyt_tensor_require(x_v, "gelu_backward");
  if (!g || !x) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(g, x) || g->dtype != x->dtype || g->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.gelu_backward: floating-point shape/dtype mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  const double c0 = 0.7978845608028654;
  const double c1 = 0.044715;
  for (size_t i = 0; i < g->numel; i++) {
    double xv = jyt_tensor_read_elem_f64(x, jyt_tensor_logical_to_storage_index(x, i));
    double gv = jyt_tensor_read_elem_f64(g, jyt_tensor_logical_to_storage_index(g, i));
    double u = c0 * (xv + c1 * xv * xv * xv);
    double t = tanh(u);
    double sech2 = 1.0 - t * t;
    double du_dx = c0 * (1.0 + 3.0 * c1 * xv * xv);
    double dy_dx = 0.5 * (1.0 + t) + 0.5 * xv * sech2 * du_dx;
    double r = gv * dy_dx;
    if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[i] = (float)r;
    else ((double *)out->storage->data)[i] = r;
  }
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_softmax_value(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "softmax");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_softmax_core(a)));
}

JytValue *jyt_llvm_tensor_softmax_backward_value(JytValue *grad_v, JytValue *probs_v) {
  JytTensor *g = jyt_tensor_require(grad_v, "softmax_backward");
  JytTensor *p = jyt_tensor_require(probs_v, "softmax_backward");
  if (!g || !p) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(g, p) || g->dtype != p->dtype || g->dtype == JYT_TENSOR_I64 || g->ndim == 0) {
    jyt_runtime_error("tensor.softmax_backward: floating-point shape/dtype mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  JytTensor *gc = g->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(g, g->dtype, g->device_pref);
  JytTensor *pc = p->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(p, p->dtype, p->device_pref);
  const JytTensor *ug = gc ? gc : g;
  const JytTensor *up = pc ? pc : p;
  size_t cols = (size_t)g->shape[g->ndim - 1];
  size_t rows = (cols > 0) ? (g->numel / cols) : 0u;
  for (size_t r = 0; r < rows; r++) {
    double dot = 0.0;
    for (size_t c = 0; c < cols; c++) {
      dot += jyt_tensor_read_elem_f64(ug, ug->offset + r * cols + c) *
             jyt_tensor_read_elem_f64(up, up->offset + r * cols + c);
    }
    for (size_t c = 0; c < cols; c++) {
      double gv = jyt_tensor_read_elem_f64(ug, ug->offset + r * cols + c);
      double pv = jyt_tensor_read_elem_f64(up, up->offset + r * cols + c);
      double dx = pv * (gv - dot);
      if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[r * cols + c] = (float)dx;
      else ((double *)out->storage->data)[r * cols + c] = dx;
    }
  }
  jyt_tensor_release(gc);
  jyt_tensor_release(pc);
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_layer_norm_value(JytValue *a_v, double eps) {
  JytTensor *a = jyt_tensor_require(a_v, "layer_norm");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_layer_norm_core(a, eps)));
}

JytValue *jyt_llvm_tensor_layer_norm_backward_value(JytValue *grad_v, JytValue *x_v, double eps) {
  JytTensor *g = jyt_tensor_require(grad_v, "layer_norm_backward");
  JytTensor *x = jyt_tensor_require(x_v, "layer_norm_backward");
  if (!g || !x) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(g, x) || g->dtype != x->dtype || g->dtype == JYT_TENSOR_I64 || g->ndim == 0) {
    jyt_runtime_error("tensor.layer_norm_backward: floating-point shape/dtype mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  JytTensor *gc = g->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(g, g->dtype, g->device_pref);
  JytTensor *xc = x->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(x, x->dtype, x->device_pref);
  const JytTensor *ug = gc ? gc : g;
  const JytTensor *ux = xc ? xc : x;
  size_t cols = (size_t)g->shape[g->ndim - 1];
  size_t rows = (cols > 0) ? (g->numel / cols) : 0u;
  for (size_t r = 0; r < rows; r++) {
    double mean = 0.0;
    for (size_t c = 0; c < cols; c++) mean += jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c);
    mean /= (double)cols;
    double var = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double d = jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) - mean;
      var += d * d;
    }
    var /= (double)cols;
    double inv_std = 1.0 / sqrt(var + eps);
    double sum_g = 0.0, sum_gx = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double gv = jyt_tensor_read_elem_f64(ug, ug->offset + r * cols + c);
      double xhat = (jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) - mean) * inv_std;
      sum_g += gv;
      sum_gx += gv * xhat;
    }
    double inv_n = 1.0 / (double)cols;
    for (size_t c = 0; c < cols; c++) {
      double gv = jyt_tensor_read_elem_f64(ug, ug->offset + r * cols + c);
      double xhat = (jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) - mean) * inv_std;
      double dx = inv_std * (gv - inv_n * sum_g - inv_n * xhat * sum_gx);
      if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[r * cols + c] = (float)dx;
      else ((double *)out->storage->data)[r * cols + c] = dx;
    }
  }
  jyt_tensor_release(gc);
  jyt_tensor_release(xc);
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

/* Batched Scaled Dot-Product Attention: Q, K, V are [B, T, D] (or 2D [T, D]).
 * Returns {output: Tensor, weights: Tensor}. */
JytValue *jyt_llvm_tensor_batched_attention_value(JytValue *q_v, JytValue *k_v, JytValue *v_v, int64_t causal) {
  JytTensor *q = jyt_tensor_require(q_v, "batched_attention");
  JytTensor *k = jyt_tensor_require(k_v, "batched_attention");
  JytTensor *v = jyt_tensor_require(v_v, "batched_attention");
  if (!q || !k || !v) return jyt_llvm_box_value(jyt_nil());
  if ((q->ndim != 2 && q->ndim != 3) || q->ndim != k->ndim || q->ndim != v->ndim ||
      q->dtype != k->dtype || q->dtype != v->dtype || q->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.batched_attention expects matching 2D [T,D] or 3D [B,T,D] float tensors");
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t batch = (q->ndim == 3) ? (size_t)q->shape[0] : 1u;
  size_t Tq = (size_t)q->shape[q->ndim - 2];
  size_t D = (size_t)q->shape[q->ndim - 1];
  size_t Tk = (size_t)k->shape[k->ndim - 2];
  size_t Dv = (size_t)v->shape[v->ndim - 1];
  if ((size_t)k->shape[k->ndim - 1] != D || (size_t)v->shape[v->ndim - 2] != Tk ||
      (q->ndim == 3 && (k->shape[0] != q->shape[0] || v->shape[0] != q->shape[0]))) {
    jyt_runtime_error("tensor.batched_attention dimension mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }

  uint8_t dev = q->device_pref;
  /* Transpose K on last two dims (zero-copy view -> contiguous if 3D). */
  int64_t kt_shape[3];
  JytTensor *kt = NULL;
  if (q->ndim == 2) {
    kt_shape[0] = (int64_t)D; kt_shape[1] = (int64_t)Tk;
  } else {
    kt_shape[0] = (int64_t)batch; kt_shape[1] = (int64_t)D; kt_shape[2] = (int64_t)Tk;
  }
  kt = jyt_tensor_alloc_new(q->ndim, kt_shape, k->dtype, dev, 0);
  if (!kt) return jyt_llvm_box_value(jyt_nil());
  JytTensor *kc = k->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(k, k->dtype, dev);
  const JytTensor *uk = kc ? kc : k;
  for (size_t b = 0; b < batch; b++) {
    for (size_t t = 0; t < Tk; t++) {
      for (size_t d = 0; d < D; d++) {
        size_t sidx = uk->offset + b * Tk * D + t * D + d;
        size_t didx = b * D * Tk + d * Tk + t;
        if (k->dtype == JYT_TENSOR_F32) ((float *)kt->storage->data)[didx] = ((const float *)uk->storage->data)[sidx];
        else ((double *)kt->storage->data)[didx] = ((const double *)uk->storage->data)[sidx];
      }
    }
  }
  jyt_tensor_release(kc);

  double scale = (D > 0) ? (1.0 / sqrt((double)D)) : 1.0;
  JytTensor *scores = jyt_tensor_matmul_core(q, kt, scale);
  jyt_tensor_release(kt);
  if (!scores) return jyt_llvm_box_value(jyt_nil());

  /* Apply causal mask cleanly without nil boxing (Guardrail #3). */
  if (causal) {
    for (size_t b = 0; b < batch; b++) {
      for (size_t r = 0; r < Tq; r++) {
        for (size_t c = r + 1; c < Tk; c++) {
          size_t idx = b * Tq * Tk + r * Tk + c;
          if (scores->dtype == JYT_TENSOR_F32) ((float *)scores->storage->data)[idx] = -1.0e9f;
          else ((double *)scores->storage->data)[idx] = -1.0e9;
        }
      }
    }
  }

  JytTensor *weights = jyt_tensor_softmax_core(scores);
  jyt_tensor_release(scores);
  if (!weights) return jyt_llvm_box_value(jyt_nil());

  /* Zero exact upper-triangle weights under causal mask so causal_weights[0][1] == 0.0 exactly. */
  if (causal) {
    for (size_t b = 0; b < batch; b++) {
      for (size_t r = 0; r < Tq; r++) {
        for (size_t c = r + 1; c < Tk; c++) {
          size_t idx = b * Tq * Tk + r * Tk + c;
          if (weights->dtype == JYT_TENSOR_F32) ((float *)weights->storage->data)[idx] = 0.0f;
          else ((double *)weights->storage->data)[idx] = 0.0;
        }
      }
    }
  }

  (void)Dv;
  JytTensor *output = jyt_tensor_matmul_core(weights, v, 1.0);
  if (!output) {
    jyt_tensor_release(weights);
    return jyt_llvm_box_value(jyt_nil());
  }

  JytJsonObject *res = jyt_json_object_new();
  jyt_json_object_set_take(res, "output", jyt_tensor_value_take(output));
  jyt_json_object_set_take(res, "weights", jyt_tensor_value_take(weights));
  return jyt_llvm_box_value(jyt_json_value_take(res));
}

/* Reverse-mode autograd for batched scaled dot-product attention.
 * Returns {dq, dk, dv}. */
JytValue *jyt_llvm_tensor_batched_attention_backward_value(JytValue *grad_v, JytValue *q_v, JytValue *k_v, JytValue *v_v, JytValue *w_v) {
  JytTensor *grad = jyt_tensor_require(grad_v, "attention_backward");
  JytTensor *q = jyt_tensor_require(q_v, "attention_backward");
  JytTensor *k = jyt_tensor_require(k_v, "attention_backward");
  JytTensor *v = jyt_tensor_require(v_v, "attention_backward");
  JytTensor *w = jyt_tensor_require(w_v, "attention_backward");
  if (!grad || !q || !k || !v || !w) return jyt_llvm_box_value(jyt_nil());

  size_t batch = (q->ndim == 3) ? (size_t)q->shape[0] : 1u;
  size_t Tq = (size_t)q->shape[q->ndim - 2];
  size_t D = (size_t)q->shape[q->ndim - 1];
  size_t Tk = (size_t)k->shape[k->ndim - 2];
  size_t Dv = (size_t)v->shape[v->ndim - 1];
  uint8_t dev = q->device_pref;
  double scale = (D > 0) ? (1.0 / sqrt((double)D)) : 1.0;

  /* 1. dV = W^T @ grad */
  int64_t wt_shape[3];
  if (q->ndim == 2) { wt_shape[0] = (int64_t)Tk; wt_shape[1] = (int64_t)Tq; }
  else { wt_shape[0] = (int64_t)batch; wt_shape[1] = (int64_t)Tk; wt_shape[2] = (int64_t)Tq; }
  JytTensor *wt = jyt_tensor_alloc_new(q->ndim, wt_shape, w->dtype, dev, 0);
  JytTensor *wc = w->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(w, w->dtype, dev);
  const JytTensor *uw = wc ? wc : w;
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tq; r++) {
      for (size_t c = 0; c < Tk; c++) {
        size_t s = uw->offset + b * Tq * Tk + r * Tk + c;
        size_t d = b * Tk * Tq + c * Tq + r;
        if (w->dtype == JYT_TENSOR_F32) ((float *)wt->storage->data)[d] = ((const float *)uw->storage->data)[s];
        else ((double *)wt->storage->data)[d] = ((const double *)uw->storage->data)[s];
      }
    }
  }
  jyt_tensor_release(wc);
  JytTensor *dv = jyt_tensor_matmul_core(wt, grad, 1.0);
  jyt_tensor_release(wt);
  if (!dv) return jyt_llvm_box_value(jyt_nil());

  /* 2. dW = grad @ V^T */
  int64_t vt_shape[3];
  if (q->ndim == 2) { vt_shape[0] = (int64_t)Dv; vt_shape[1] = (int64_t)Tk; }
  else { vt_shape[0] = (int64_t)batch; vt_shape[1] = (int64_t)Dv; vt_shape[2] = (int64_t)Tk; }
  JytTensor *vt = jyt_tensor_alloc_new(q->ndim, vt_shape, v->dtype, dev, 0);
  JytTensor *vc = v->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(v, v->dtype, dev);
  const JytTensor *uv = vc ? vc : v;
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tk; r++) {
      for (size_t c = 0; c < Dv; c++) {
        size_t s = uv->offset + b * Tk * Dv + r * Dv + c;
        size_t d = b * Dv * Tk + c * Tk + r;
        if (v->dtype == JYT_TENSOR_F32) ((float *)vt->storage->data)[d] = ((const float *)uv->storage->data)[s];
        else ((double *)vt->storage->data)[d] = ((const double *)uv->storage->data)[s];
      }
    }
  }
  jyt_tensor_release(vc);
  JytTensor *dw = jyt_tensor_matmul_core(grad, vt, 1.0);
  jyt_tensor_release(vt);
  if (!dw) { jyt_tensor_release(dv); return jyt_llvm_box_value(jyt_nil()); }

  /* 3. dScores = softmax_backward(dW, W) * scale */
  JytTensor *dscores = jyt_tensor_alloc_new(w->ndim, w->shape, w->dtype, dev, 0);
  JytTensor *wc2 = w->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(w, w->dtype, dev);
  const JytTensor *uw2 = wc2 ? wc2 : w;
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tq; r++) {
      double dot = 0.0;
      for (size_t c = 0; c < Tk; c++) {
        size_t idx = b * Tq * Tk + r * Tk + c;
        dot += jyt_tensor_read_elem_f64(dw, idx) * jyt_tensor_read_elem_f64(uw2, uw2->offset + idx);
      }
      for (size_t c = 0; c < Tk; c++) {
        size_t idx = b * Tq * Tk + r * Tk + c;
        double pv = jyt_tensor_read_elem_f64(uw2, uw2->offset + idx);
        double gv = jyt_tensor_read_elem_f64(dw, idx);
        double ds = pv * (gv - dot) * scale;
        if (dscores->dtype == JYT_TENSOR_F32) ((float *)dscores->storage->data)[idx] = (float)ds;
        else ((double *)dscores->storage->data)[idx] = ds;
      }
    }
  }
  jyt_tensor_release(wc2);
  jyt_tensor_release(dw);

  /* 4. dQ = dScores @ K */
  JytTensor *dq = jyt_tensor_matmul_core(dscores, k, 1.0);

  /* 5. dK = dScores^T @ Q */
  int64_t dst_shape[3];
  if (q->ndim == 2) { dst_shape[0] = (int64_t)Tk; dst_shape[1] = (int64_t)Tq; }
  else { dst_shape[0] = (int64_t)batch; dst_shape[1] = (int64_t)Tk; dst_shape[2] = (int64_t)Tq; }
  JytTensor *dst = jyt_tensor_alloc_new(q->ndim, dst_shape, dscores->dtype, dev, 0);
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tq; r++) {
      for (size_t c = 0; c < Tk; c++) {
        size_t s = b * Tq * Tk + r * Tk + c;
        size_t d = b * Tk * Tq + c * Tq + r;
        if (dscores->dtype == JYT_TENSOR_F32) ((float *)dst->storage->data)[d] = ((const float *)dscores->storage->data)[s];
        else ((double *)dst->storage->data)[d] = ((const double *)dscores->storage->data)[s];
      }
    }
  }
  jyt_tensor_release(dscores);
  JytTensor *dk = jyt_tensor_matmul_core(dst, q, 1.0);
  jyt_tensor_release(dst);

  if (!dq || !dk) {
    jyt_tensor_release(dv);
    jyt_tensor_release(dq);
    jyt_tensor_release(dk);
    return jyt_llvm_box_value(jyt_nil());
  }

  JytJsonObject *res = jyt_json_object_new();
  jyt_json_object_set_take(res, "dq", jyt_tensor_value_take(dq));
  jyt_json_object_set_take(res, "dk", jyt_tensor_value_take(dk));
  jyt_json_object_set_take(res, "dv", jyt_tensor_value_take(dv));
  return jyt_llvm_box_value(jyt_json_value_take(res));
}

double jyt_llvm_tensor_mse_loss_f64(JytValue *pred_v, JytValue *target_v) {
  JytTensor *p = jyt_tensor_require(pred_v, "mse_loss");
  JytTensor *t = jyt_tensor_require(target_v, "mse_loss");
  if (!p || !t || p->numel == 0) return 0.0;
  if (!jyt_tensor_same_shape(p, t)) {
    jyt_runtime_error("tensor.mse_loss: shape mismatch");
    return 0.0;
  }
  double sum = 0.0;
  for (size_t i = 0; i < p->numel; i++) {
    double d = jyt_tensor_read_elem_f64(p, jyt_tensor_logical_to_storage_index(p, i)) -
               jyt_tensor_read_elem_f64(t, jyt_tensor_logical_to_storage_index(t, i));
    sum += d * d;
  }
  double loss = sum / (double)p->numel;
  if (!isfinite(loss)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.mse_loss produced infinity or NaN");
    return 0.0;
  }
  return loss;
}

JytValue *jyt_llvm_tensor_mse_backward_value(JytValue *pred_v, JytValue *target_v) {
  JytTensor *p = jyt_tensor_require(pred_v, "mse_backward");
  JytTensor *t = jyt_tensor_require(target_v, "mse_backward");
  if (!p || !t) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(p, t)) {
    jyt_runtime_error("tensor.mse_backward: shape mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(p->ndim, p->shape, p->dtype, p->device_pref, 0);
  if (!out || p->numel == 0) return jyt_llvm_box_value(jyt_tensor_value_take(out));
  double scale = 2.0 / (double)p->numel;
  for (size_t i = 0; i < p->numel; i++) {
    double d = (jyt_tensor_read_elem_f64(p, jyt_tensor_logical_to_storage_index(p, i)) -
                jyt_tensor_read_elem_f64(t, jyt_tensor_logical_to_storage_index(t, i))) * scale;
    if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[i] = (float)d;
    else ((double *)out->storage->data)[i] = d;
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_sgd_step_value(JytValue *param_v, JytValue *grad_v, double lr) {
  JytTensor *p = jyt_tensor_require(param_v, "sgd_step");
  JytTensor *g = jyt_tensor_require(grad_v, "sgd_step");
  if (!p || !g) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(p, g) || p->dtype != g->dtype) {
    jyt_runtime_error("tensor.sgd_step: shape/dtype mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(p->ndim, p->shape, p->dtype, p->device_pref, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  for (size_t i = 0; i < p->numel; i++) {
    double pv = jyt_tensor_read_elem_f64(p, jyt_tensor_logical_to_storage_index(p, i));
    double gv = jyt_tensor_read_elem_f64(g, jyt_tensor_logical_to_storage_index(g, i));
    double nv = pv - lr * gv;
    if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[i] = (float)nv;
    else if (out->dtype == JYT_TENSOR_F64) ((double *)out->storage->data)[i] = nv;
    else ((int64_t *)out->storage->data)[i] = (int64_t)nv;
  }
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_sum_axis_value(JytValue *a_v, int64_t axis) {
  JytTensor *a = jyt_tensor_require(a_v, "sum_axis");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  if (a->ndim == 0) {
    jyt_tensor_retain(a);
    return jyt_llvm_box_value(jyt_tensor_value_take(a));
  }
  if (axis < 0) axis += (int64_t)a->ndim;
  if (axis < 0 || axis >= (int64_t)a->ndim) {
    jyt_runtime_error("tensor.sum_axis: axis out of range");
    return jyt_llvm_box_value(jyt_nil());
  }
  int64_t out_shape[JYT_TENSOR_MAX_DIMS];
  uint8_t out_ndim = 0;
  for (uint8_t d = 0; d < a->ndim; d++) {
    if ((int64_t)d != axis) out_shape[out_ndim++] = a->shape[d];
  }
  JytTensor *out = jyt_tensor_alloc_new(out_ndim, out_shape, a->dtype, a->device_pref, 1);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  size_t outer = 1u, inner = 1u, ax_len = (size_t)a->shape[axis];
  for (int64_t d = 0; d < axis; d++) outer *= (size_t)a->shape[d];
  for (uint8_t d = (uint8_t)(axis + 1); d < a->ndim; d++) inner *= (size_t)a->shape[d];
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const JytTensor *ua = ac ? ac : a;
  for (size_t o = 0; o < outer; o++) {
    for (size_t k = 0; k < ax_len; k++) {
      for (size_t in = 0; in < inner; in++) {
        size_t sidx = ua->offset + (o * ax_len + k) * inner + in;
        size_t didx = o * inner + in;
        if (out->dtype == JYT_TENSOR_F32) ((float *)out->storage->data)[didx] += ((const float *)ua->storage->data)[sidx];
        else if (out->dtype == JYT_TENSOR_F64) ((double *)out->storage->data)[didx] += ((const double *)ua->storage->data)[sidx];
        else ((int64_t *)out->storage->data)[didx] += ((const int64_t *)ua->storage->data)[sidx];
      }
    }
  }
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

/* ----------------------------------------------------------------------------
 * Fast 2D Matrix-Rows <-> Tensor Bridge (re-backs stdlib:Matrix on Tensor/AMX
 * while preserving 100% Int vs Float array fidelity for all existing specs!)
 * ---------------------------------------------------------------------------- */

static int jyt_rows_are_all_i64(JytJsonArray *rows) {
  if (!rows || rows->count == 0) return 1;
  JytArrayRepr outer_repr = jyt_json_array_repr(rows);
  if (outer_repr != JYT_ARRAY_REPR_BOXED) return 0;
  for (size_t r = 0; r < rows->count; r++) {
    JytValue rv = rows->storage.items[r];
    if (rv.kind != JYT_ARRAY || !rv.as.array_value) return 0;
    JytJsonArray *row = rv.as.array_value;
    JytArrayRepr rr = jyt_json_array_repr(row);
    if (rr == JYT_ARRAY_REPR_I64 || rr == JYT_ARRAY_REPR_EMPTY) continue;
    if (rr == JYT_ARRAY_REPR_F64) return 0;
    if (rr == JYT_ARRAY_REPR_BOXED) {
      for (size_t c = 0; c < row->count; c++) {
        if (row->storage.items[c].kind != JYT_INT) return 0;
      }
    } else {
      return 0;
    }
  }
  return 1;
}

static JytTensor *jyt_rows_to_tensor_2d(JytJsonArray *rows, uint8_t dtype) {
  size_t R = rows ? rows->count : 0u;
  size_t C = 0u;
  if (R > 0 && jyt_json_array_repr(rows) == JYT_ARRAY_REPR_BOXED) {
    JytValue r0 = rows->storage.items[0];
    if (r0.kind == JYT_ARRAY && r0.as.array_value) C = r0.as.array_value->count;
  }
  int64_t shape[2] = {(int64_t)R, (int64_t)C};
  JytTensor *t = jyt_tensor_alloc_new(2, shape, dtype, JYT_TENSOR_DEV_AUTO, 0);
  if (!t || R == 0 || C == 0) return t;
  for (size_t r = 0; r < R; r++) {
    JytValue rv = rows->storage.items[r];
    if (rv.kind != JYT_ARRAY || !rv.as.array_value || rv.as.array_value->count != C) {
      jyt_tensor_release(t);
      jyt_runtime_error("Matrix: non-rectangular rows");
      return NULL;
    }
    JytJsonArray *row = rv.as.array_value;
    JytArrayRepr rr = jyt_json_array_repr(row);
    if (dtype == JYT_TENSOR_F64) {
      double *dst = (double *)t->storage->data + r * C;
      if (rr == JYT_ARRAY_REPR_F64) {
        memcpy(dst, row->storage.f64_items, C * sizeof(double));
      } else if (rr == JYT_ARRAY_REPR_I64) {
        for (size_t c = 0; c < C; c++) dst[c] = (double)row->storage.i64_items[c];
      } else if (rr == JYT_ARRAY_REPR_BOXED) {
        for (size_t c = 0; c < C; c++) {
          double v = 0.0;
          if (!jyt_tensor_extract_number_f64(&row->storage.items[c], &v)) {
            jyt_tensor_release(t);
            jyt_runtime_error("Matrix: expected numeric elements");
            return NULL;
          }
          dst[c] = v;
        }
      }
    } else {
      int64_t *dst = (int64_t *)t->storage->data + r * C;
      if (rr == JYT_ARRAY_REPR_I64) {
        memcpy(dst, row->storage.i64_items, C * sizeof(int64_t));
      } else if (rr == JYT_ARRAY_REPR_BOXED) {
        for (size_t c = 0; c < C; c++) dst[c] = (int64_t)row->storage.items[c].as.int_value;
      }
    }
  }
  return t;
}

/* Fast conversion of 2D contiguous Tensor -> Array[Array] using bulk unboxed row allocation! */
static JytValue jyt_tensor_2d_to_rows_fast(const JytTensor *t) {
  size_t R = (t->ndim >= 1) ? (size_t)t->shape[0] : 0u;
  size_t C = (t->ndim >= 2) ? (size_t)t->shape[1] : 0u;
  JytJsonArray *outer = jyt_json_array_new();
  if (R == 0) return jyt_json_array_value_take(outer);
  JytTensor *tc = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, t->device_pref);
  const JytTensor *u = tc ? tc : t;
  for (size_t r = 0; r < R; r++) {
    JytJsonArray *row = jyt_json_array_new();
    if (C > 0) {
      if (u->dtype == JYT_TENSOR_F64) {
        const double *src = (const double *)u->storage->data + u->offset + r * C;
        jyt_json_array_resize_storage(row, C, JYT_ARRAY_REPR_F64);
        memcpy(row->storage.f64_items, src, C * sizeof(double));
        row->count = C;
      } else if (u->dtype == JYT_TENSOR_I64) {
        const int64_t *src = (const int64_t *)u->storage->data + u->offset + r * C;
        jyt_json_array_resize_storage(row, C, JYT_ARRAY_REPR_I64);
        memcpy(row->storage.i64_items, src, C * sizeof(int64_t));
        row->count = C;
      } else {
        const float *src = (const float *)u->storage->data + u->offset + r * C;
        jyt_json_array_resize_storage(row, C, JYT_ARRAY_REPR_F64);
        for (size_t c = 0; c < C; c++) row->storage.f64_items[c] = (double)src[c];
        row->count = C;
      }
    }
    jyt_json_array_append_take(outer, jyt_json_array_value_take(row));
  }
  jyt_tensor_release(tc);
  return jyt_json_array_value_take(outer);
}

JytValue *jyt_llvm_tensor_matrix_multiply_rows_value(JytValue *left_v, JytValue *right_v) {
  jyt_tensor_ensure_ops();
  if (!left_v || ((uintptr_t)left_v & 1u) != 0u || left_v->kind != JYT_ARRAY || !left_v->as.array_value ||
      !right_v || ((uintptr_t)right_v & 1u) != 0u || right_v->kind != JYT_ARRAY || !right_v->as.array_value) {
    jyt_runtime_error("Matrix.multiply expects valid matrix rows");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytJsonArray *lr = left_v->as.array_value;
  JytJsonArray *rr = right_v->as.array_value;
  if (lr->count == 0 || rr->count == 0) {
    return jyt_llvm_box_value(jyt_json_array_value_take(jyt_json_array_new()));
  }
  uint8_t dtype = (jyt_rows_are_all_i64(lr) && jyt_rows_are_all_i64(rr)) ? JYT_TENSOR_I64 : JYT_TENSOR_F64;
  double t_conv_in0 = jyt_tensor_now_us();
  JytTensor *a = jyt_rows_to_tensor_2d(lr, dtype);
  JytTensor *b = a ? jyt_rows_to_tensor_2d(rr, dtype) : NULL;
  double conv_in_us = jyt_tensor_now_us() - t_conv_in0;
  JytTensor *c = (a && b) ? jyt_tensor_matmul_core(a, b, 1.0) : NULL;
  double t_conv_out0 = jyt_tensor_now_us();
  JytValue out = c ? jyt_tensor_2d_to_rows_fast(c) : jyt_nil();
  double conv_out_us = jyt_tensor_now_us() - t_conv_out0;
  jyt_tensor_last_convert_us += conv_in_us + conv_out_us;
  jyt_tensor_release(c);
  jyt_tensor_release(b);
  jyt_tensor_release(a);
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_tensor_matrix_binop_rows_value(JytValue *left_v, JytValue *right_v, int64_t op_code) {
  jyt_tensor_ensure_ops();
  if (!left_v || ((uintptr_t)left_v & 1u) != 0u || left_v->kind != JYT_ARRAY || !left_v->as.array_value ||
      !right_v || ((uintptr_t)right_v & 1u) != 0u || right_v->kind != JYT_ARRAY || !right_v->as.array_value) {
    jyt_runtime_error("Matrix elementwise op expects valid matrix rows");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytJsonArray *lr = left_v->as.array_value;
  JytJsonArray *rr = right_v->as.array_value;
  if (lr->count == 0) return jyt_llvm_box_value(jyt_json_array_value_take(jyt_json_array_new()));
  uint8_t dtype = (jyt_rows_are_all_i64(lr) && jyt_rows_are_all_i64(rr)) ? JYT_TENSOR_I64 : JYT_TENSOR_F64;
  JytTensor *a = jyt_rows_to_tensor_2d(lr, dtype);
  JytTensor *b = a ? jyt_rows_to_tensor_2d(rr, dtype) : NULL;
  JytTensor *c = (a && b) ? jyt_tensor_binop_core(a, b, (int)op_code) : NULL;
  JytValue out = c ? jyt_tensor_2d_to_rows_fast(c) : jyt_nil();
  jyt_tensor_release(c);
  jyt_tensor_release(b);
  jyt_tensor_release(a);
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_tensor_matrix_scale_rows_value(JytValue *rows_v, JytValue *scalar_v) {
  jyt_tensor_ensure_ops();
  if (!rows_v || ((uintptr_t)rows_v & 1u) != 0u || rows_v->kind != JYT_ARRAY || !rows_v->as.array_value) {
    jyt_runtime_error("Matrix.scale expects valid matrix rows");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytJsonArray *rows = rows_v->as.array_value;
  if (rows->count == 0) return jyt_llvm_box_value(jyt_json_array_value_take(jyt_json_array_new()));
  int scalar_is_int = (((uintptr_t)scalar_v & 1u) != 0u) || (scalar_v && scalar_v->kind == JYT_INT);
  double sc = 0.0;
  if (!jyt_tensor_extract_number_f64(scalar_v, &sc)) {
    jyt_runtime_error("Matrix.scale expects a numeric scalar");
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t dtype = (scalar_is_int && jyt_rows_are_all_i64(rows)) ? JYT_TENSOR_I64 : JYT_TENSOR_F64;
  JytTensor *a = jyt_rows_to_tensor_2d(rows, dtype);
  JytTensor *c = a ? jyt_tensor_scale_core(a, sc) : NULL;
  JytValue out = c ? jyt_tensor_2d_to_rows_fast(c) : jyt_nil();
  jyt_tensor_release(c);
  jyt_tensor_release(a);
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_tensor_matrix_transpose_rows_value(JytValue *rows_v) {
  jyt_tensor_ensure_ops();
  if (!rows_v || ((uintptr_t)rows_v & 1u) != 0u || rows_v->kind != JYT_ARRAY || !rows_v->as.array_value) {
    jyt_runtime_error("Matrix.transpose expects valid matrix rows");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytJsonArray *rows = rows_v->as.array_value;
  if (rows->count == 0) return jyt_llvm_box_value(jyt_json_array_value_take(jyt_json_array_new()));
  uint8_t dtype = jyt_rows_are_all_i64(rows) ? JYT_TENSOR_I64 : JYT_TENSOR_F64;
  JytTensor *a = jyt_rows_to_tensor_2d(rows, dtype);
  if (!a) return jyt_llvm_box_value(jyt_nil());
  size_t R = (size_t)a->shape[0], C = (size_t)a->shape[1];
  int64_t tshape[2] = {(int64_t)C, (int64_t)R};
  JytTensor *at = jyt_tensor_alloc_new(2, tshape, dtype, JYT_TENSOR_DEV_AUTO, 0);
  if (at && R > 0 && C > 0) {
    if (dtype == JYT_TENSOR_F64) {
#if defined(__APPLE__)
      if (jyt_tb.vdsp_mtrans_d) {
        jyt_tb.vdsp_mtrans_d((const double *)a->storage->data, 1, (double *)at->storage->data, 1, (unsigned long)C, (unsigned long)R);
      } else
#endif
      {
        const double *src = (const double *)a->storage->data;
        double *dst = (double *)at->storage->data;
        for (size_t r = 0; r < R; r++) for (size_t c = 0; c < C; c++) dst[c * R + r] = src[r * C + c];
      }
    } else {
      const int64_t *src = (const int64_t *)a->storage->data;
      int64_t *dst = (int64_t *)at->storage->data;
      for (size_t r = 0; r < R; r++) for (size_t c = 0; c < C; c++) dst[c * R + r] = src[r * C + c];
    }
  }
  JytValue out = at ? jyt_tensor_2d_to_rows_fast(at) : jyt_nil();
  jyt_tensor_release(at);
  jyt_tensor_release(a);
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_tensor_matrix_dot_value(JytValue *left_v, JytValue *right_v) {
  jyt_tensor_ensure_ops();
  if (!left_v || ((uintptr_t)left_v & 1u) != 0u || left_v->kind != JYT_ARRAY || !left_v->as.array_value ||
      !right_v || ((uintptr_t)right_v & 1u) != 0u || right_v->kind != JYT_ARRAY || !right_v->as.array_value) {
    jyt_runtime_error("Matrix.dot expects two Arrays");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytJsonArray *la = left_v->as.array_value;
  JytJsonArray *ra = right_v->as.array_value;
  size_t n = la->count < ra->count ? la->count : ra->count;
  if (n == 0) return jyt_llvm_box_value(jyt_int(0));
  JytArrayRepr lr = jyt_json_array_repr(la);
  JytArrayRepr rr = jyt_json_array_repr(ra);
  if (lr == JYT_ARRAY_REPR_I64 && rr == JYT_ARRAY_REPR_I64) {
    int64_t acc = 0;
    for (size_t i = 0; i < n; i++) acc += la->storage.i64_items[i] * ra->storage.i64_items[i];
    return jyt_llvm_box_value(jyt_int((long)acc));
  }
  if (lr == JYT_ARRAY_REPR_F64 && rr == JYT_ARRAY_REPR_F64) {
    double acc = 0.0;
    for (size_t i = 0; i < n; i++) acc += la->storage.f64_items[i] * ra->storage.f64_items[i];
    if (!isfinite(acc)) { jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "Matrix.dot produced infinity or NaN"); return jyt_llvm_box_value(jyt_nil()); }
    return jyt_llvm_box_value(jyt_float(acc));
  }
  int all_int = 1;
  double dacc = 0.0;
  int64_t iacc = 0;
  for (size_t i = 0; i < n; i++) {
    JytValue lv = jyt_json_array_get_elem(la, i);
    JytValue rv = jyt_json_array_get_elem(ra, i);
    if (lv.kind == JYT_INT && rv.kind == JYT_INT && all_int) {
      iacc += (int64_t)lv.as.int_value * (int64_t)rv.as.int_value;
      dacc += (double)lv.as.int_value * (double)rv.as.int_value;
    } else {
      all_int = 0;
      double ld = 0.0, rd = 0.0;
      if (!jyt_tensor_extract_number_f64(&lv, &ld) || !jyt_tensor_extract_number_f64(&rv, &rd)) {
        jyt_runtime_error("Matrix.dot expects numeric arrays");
        return jyt_llvm_box_value(jyt_nil());
      }
      dacc += ld * rd;
    }
  }
  if (all_int) return jyt_llvm_box_value(jyt_int((long)iacc));
  if (!isfinite(dacc)) { jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "Matrix.dot produced infinity or NaN"); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_float(dacc));
}

