// SPDX-License-Identifier: Apache-2.0
/* ----------------------------------------------------------------------------
 * Array <-> Tensor conversion helpers (unboxed HEY_ARRAY_REPR_F64/I64 fast paths)
 * ---------------------------------------------------------------------------- */

static int hey_tensor_flatten_array_rec(const HeyValue *val, uint8_t dtype, void *dst, size_t *cursor, size_t cap) {
  if (!val) return 0;
  if (((uintptr_t)val & 1u) != 0u || val->kind == HEY_INT || val->kind == HEY_FLOAT) {
    if (*cursor >= cap) return 0;
    if (dtype == HEY_TENSOR_I64) {
      int64_t iv = 0;
      if (!hey_tensor_extract_i64(val, &iv)) return 0;
      ((int64_t *)dst)[(*cursor)++] = iv;
    } else {
      double dv = 0.0;
      if (!hey_tensor_extract_number_f64(val, &dv)) return 0;
      if (dtype == HEY_TENSOR_F32) ((float *)dst)[(*cursor)++] = (float)dv;
      else if (dtype == HEY_TENSOR_F16) ((uint16_t *)dst)[(*cursor)++] = hey_f32_to_f16((float)dv);
      else if (dtype == HEY_TENSOR_BF16) ((uint16_t *)dst)[(*cursor)++] = hey_f32_to_bf16((float)dv);
      else ((double *)dst)[(*cursor)++] = dv;
    }
    return 1;
  }
  if (val->kind != HEY_ARRAY || !val->as.array_value) return 0;
  HeyJsonArray *arr = val->as.array_value;
  HeyArrayRepr repr = hey_json_array_repr(arr);
  size_t n = arr->count;
  if (n == 0) return 1;
  if (repr == HEY_ARRAY_REPR_F64) {
    if (*cursor + n > cap) return 0;
    const double *src = arr->storage.f64_items;
    if (dtype == HEY_TENSOR_F64) {
      memcpy((double *)dst + *cursor, src, n * sizeof(double));
    } else if (dtype == HEY_TENSOR_F32) {
      float *out = (float *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (float)src[i];
    } else if (dtype == HEY_TENSOR_F16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = hey_f32_to_f16((float)src[i]);
    } else if (dtype == HEY_TENSOR_BF16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = hey_f32_to_bf16((float)src[i]);
    } else {
      int64_t *out = (int64_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (int64_t)src[i];
    }
    *cursor += n;
    return 1;
  }
  if (repr == HEY_ARRAY_REPR_I64) {
    if (*cursor + n > cap) return 0;
    const int64_t *src = arr->storage.i64_items;
    if (dtype == HEY_TENSOR_I64) {
      memcpy((int64_t *)dst + *cursor, src, n * sizeof(int64_t));
    } else if (dtype == HEY_TENSOR_F64) {
      double *out = (double *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (double)src[i];
    } else if (dtype == HEY_TENSOR_F16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = hey_f32_to_f16((float)src[i]);
    } else if (dtype == HEY_TENSOR_BF16) {
      uint16_t *out = (uint16_t *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = hey_f32_to_bf16((float)src[i]);
    } else {
      float *out = (float *)dst + *cursor;
      for (size_t i = 0; i < n; i++) out[i] = (float)src[i];
    }
    *cursor += n;
    return 1;
  }
  if (repr == HEY_ARRAY_REPR_BOXED) {
    for (size_t i = 0; i < n; i++) {
      if (!hey_tensor_flatten_array_rec(&arr->storage.items[i], dtype, dst, cursor, cap)) return 0;
    }
    return 1;
  }
  return 0;
}

static int hey_tensor_infer_shape_rec(const HeyValue *val, uint8_t *ndim, int64_t *shape) {
  if (!val || ((uintptr_t)val & 1u) != 0u || val->kind != HEY_ARRAY || !val->as.array_value) {
    return 1;
  }
  if (*ndim >= HEY_TENSOR_MAX_DIMS) return 0;
  HeyJsonArray *arr = val->as.array_value;
  shape[*ndim] = (int64_t)arr->count;
  (*ndim)++;
  if (arr->count > 0 && hey_json_array_repr(arr) == HEY_ARRAY_REPR_BOXED) {
    const HeyValue *first = &arr->storage.items[0];
    if (first->kind == HEY_ARRAY) {
      return hey_tensor_infer_shape_rec(first, ndim, shape);
    }
  }
  return 1;
}

static HeyValue hey_tensor_to_array_rec(const HeyTensor *t, uint8_t dim, size_t base_off) {
  if (dim == t->ndim) {
    if (t->dtype == HEY_TENSOR_I64) return hey_int((long)((const int64_t *)t->storage->data)[base_off]);
    return hey_float(hey_tensor_read_elem_f64(t, base_off));
  }
  int64_t n = t->shape[dim];
  int64_t stride = t->strides[dim];
  HeyJsonArray *arr = hey_json_array_new();
  if (dim + 1 == t->ndim) {
    if (n > 0) {
      if (t->dtype == HEY_TENSOR_I64) {
        hey_json_array_resize_storage(arr, (size_t)n, HEY_ARRAY_REPR_I64);
        int64_t *dst = arr->storage.i64_items;
        const int64_t *src = (const int64_t *)t->storage->data;
        if (stride == 1) memcpy(dst, src + base_off, (size_t)n * sizeof(int64_t));
        else for (int64_t i = 0; i < n; i++) dst[i] = src[(size_t)((int64_t)base_off + i * stride)];
        arr->count = (size_t)n;
      } else {
        hey_json_array_resize_storage(arr, (size_t)n, HEY_ARRAY_REPR_F64);
        double *dst = arr->storage.f64_items;
        if (t->dtype == HEY_TENSOR_F64 && stride == 1) {
          memcpy(dst, (const double *)t->storage->data + base_off, (size_t)n * sizeof(double));
        } else if (t->dtype == HEY_TENSOR_F32 && stride == 1) {
          const float *src = (const float *)t->storage->data + base_off;
          for (int64_t i = 0; i < n; i++) dst[i] = (double)src[i];
        } else {
          for (int64_t i = 0; i < n; i++) dst[i] = hey_tensor_read_elem_f64(t, (size_t)((int64_t)base_off + i * stride));
        }
        arr->count = (size_t)n;
      }
    }
    return hey_json_array_value_take(arr);
  }
  for (int64_t i = 0; i < n; i++) {
    hey_json_array_append_take(arr, hey_tensor_to_array_rec(t, (uint8_t)(dim + 1), (size_t)((int64_t)base_off + i * stride)));
  }
  return hey_json_array_value_take(arr);
}

/* ----------------------------------------------------------------------------
 * Exported hey_llvm_tensor_* extern API (callable from stdlib/Tensor.hey)
 * ---------------------------------------------------------------------------- */

HeyValue *hey_llvm_tensor_devices_value(void) {
  hey_tensor_ensure_ops();
  hey_tensor_backends_ensure();
  HeyJsonArray *arr = hey_json_array_new();

  HeyJsonObject *cpu = hey_json_object_new();
  hey_json_object_set_take(cpu, "id", hey_string("cpu"));
  hey_json_object_set_take(cpu, "backend", hey_string(hey_tb.accelerate_available ? "accelerate_amx" : (hey_tb.openblas_available ? "openblas" : "cpu_c11")));
  hey_json_object_set_take(cpu, "available", hey_bool(1));
  hey_json_object_set_take(cpu, "unified_memory", hey_bool(hey_tb.unified_memory));
  hey_json_array_append_take(arr, hey_json_value_take(cpu));

  if (hey_tb.metal_available) {
    HeyJsonObject *m = hey_json_object_new();
    hey_json_object_set_take(m, "id", hey_string("metal"));
    hey_json_object_set_take(m, "name", hey_string(hey_tb.gpu_name));
    hey_json_object_set_take(m, "backend", hey_string("metal_mps"));
    hey_json_object_set_take(m, "available", hey_bool(1));
    hey_json_object_set_take(m, "unified_memory", hey_bool(hey_tb.unified_memory));
    hey_json_object_set_take(m, "memory_bytes", hey_int((long)hey_tb.gpu_memory_bytes));
    hey_json_array_append_take(arr, hey_json_value_take(m));
  }
  if (hey_tb.cuda_available) {
    HeyJsonObject *c = hey_json_object_new();
    hey_json_object_set_take(c, "id", hey_string("cuda"));
    hey_json_object_set_take(c, "name", hey_string(hey_tb.gpu_name));
    hey_json_object_set_take(c, "backend", hey_string("cuda_cublas"));
    hey_json_object_set_take(c, "available", hey_bool(1));
    hey_json_object_set_take(c, "unified_memory", hey_bool(0));
    hey_json_array_append_take(arr, hey_json_value_take(c));
  }
  if (hey_tb.vulkan_available) {
    HeyJsonObject *vk = hey_json_object_new();
    hey_json_object_set_take(vk, "id", hey_string("vulkan"));
    hey_json_object_set_take(vk, "backend", hey_string("vulkan"));
    hey_json_object_set_take(vk, "available", hey_bool(1));
    hey_json_array_append_take(arr, hey_json_value_take(vk));
  }
  return hey_llvm_box_value(hey_json_array_value_take(arr));
}

HeyValue *hey_llvm_tensor_device_info_value(void) {
  hey_tensor_ensure_ops();
  hey_tensor_backends_ensure();
  HeyJsonObject *obj = hey_json_object_new();
  hey_json_object_set_take(obj, "default_device", hey_string("auto"));
  hey_json_object_set_take(obj, "cpu_backend", hey_string(hey_tb.accelerate_available ? "accelerate_amx" : (hey_tb.openblas_available ? "openblas" : "cpu_c11")));
  hey_json_object_set_take(obj, "gpu_backend", hey_string(hey_tb.metal_available ? "metal_mps" : (hey_tb.cuda_available ? "cuda_cublas" : (hey_tb.vulkan_available ? "vulkan" : "none"))));
  hey_json_object_set_take(obj, "gpu_available", hey_bool(hey_tensor_gpu_available()));
  hey_json_object_set_take(obj, "accelerate_available", hey_bool(hey_tb.accelerate_available));
  hey_json_object_set_take(obj, "openblas_available", hey_bool(hey_tb.openblas_available));
  hey_json_object_set_take(obj, "metal_available", hey_bool(hey_tb.metal_available));
  hey_json_object_set_take(obj, "mpsgraph_available", hey_bool(hey_tb.mpsgraph_available));
  hey_json_object_set_take(obj, "metal_compute_available", hey_bool(hey_tb.metal_available ? 1 : 0));
  hey_json_object_set_take(obj, "cuda_available", hey_bool(hey_tb.cuda_available));
  hey_json_object_set_take(obj, "vulkan_available", hey_bool(hey_tb.vulkan_available));
  hey_json_object_set_take(obj, "unified_memory", hey_bool(hey_tb.unified_memory));
  hey_json_object_set_take(obj, "gpu_name", hey_string(hey_tb.gpu_name));
  hey_json_object_set_take(obj, "gpu_memory_bytes", hey_int((long)hey_tb.gpu_memory_bytes));
  hey_json_object_set_take(obj, "last_backend", hey_string(hey_tensor_last_backend ? hey_tensor_last_backend : "none"));
  hey_json_object_set_take(obj, "last_fallback_reason", hey_string(hey_tensor_last_fallback_reason ? hey_tensor_last_fallback_reason : ""));
  hey_json_object_set_take(obj, "last_policy_reason", hey_string(hey_tensor_last_policy_reason ? hey_tensor_last_policy_reason : ""));
  hey_json_object_set_take(obj, "last_dtype", hey_string(hey_tensor_last_dtype ? hey_tensor_last_dtype : "none"));
  hey_json_object_set_take(obj, "last_device_requested", hey_string(hey_tensor_last_device_req ? hey_tensor_last_device_req : "none"));
  hey_json_object_set_take(obj, "last_setup_us", hey_float(hey_tensor_last_setup_us));
  hey_json_object_set_take(obj, "last_convert_us", hey_float(hey_tensor_last_convert_us));
  hey_json_object_set_take(obj, "last_sync_us", hey_float(hey_tensor_last_sync_us));
  return hey_llvm_box_value(hey_json_value_take(obj));
}

HeyValue *hey_llvm_tensor_last_backend_value(void) {
  hey_tensor_ensure_ops();
  return hey_llvm_box_value(hey_string(hey_tensor_last_backend ? hey_tensor_last_backend : "none"));
}

HeyValue *hey_llvm_tensor_zeros_value(HeyValue *shape_v, HeyValue *dtype_v, HeyValue *dev_v) {
  hey_tensor_ensure_ops();
  uint8_t ndim = 0, dtype = HEY_TENSOR_F64, dev = HEY_TENSOR_DEV_AUTO;
  int64_t shape[HEY_TENSOR_MAX_DIMS];
  if (!hey_tensor_parse_shape(shape_v, &ndim, shape)) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_parse_dtype(dtype_v, &dtype)) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_parse_device(dev_v, &dev)) return hey_llvm_box_value(hey_nil());
  HeyTensor *t = hey_tensor_alloc_new(ndim, shape, dtype, dev, 1);
  return hey_llvm_box_value(hey_tensor_value_take(t));
}

HeyValue *hey_llvm_tensor_full_value(HeyValue *shape_v, double fill_val, HeyValue *dtype_v, HeyValue *dev_v) {
  hey_tensor_ensure_ops();
  if (!isfinite(fill_val)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor.full: non-finite fill value");
    return hey_llvm_box_value(hey_nil());
  }
  uint8_t ndim = 0, dtype = HEY_TENSOR_F64, dev = HEY_TENSOR_DEV_AUTO;
  int64_t shape[HEY_TENSOR_MAX_DIMS];
  if (!hey_tensor_parse_shape(shape_v, &ndim, shape)) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_parse_dtype(dtype_v, &dtype)) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_parse_device(dev_v, &dev)) return hey_llvm_box_value(hey_nil());
  HeyTensor *t = hey_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) return hey_llvm_box_value(hey_nil());
  if (dtype == HEY_TENSOR_F32) {
    float fv = (float)fill_val;
    float *p = (float *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = fv;
  } else if (dtype == HEY_TENSOR_F64) {
    double *p = (double *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = fill_val;
  } else if (dtype == HEY_TENSOR_F16) {
    uint16_t hv = hey_f32_to_f16((float)fill_val);
    uint16_t *p = (uint16_t *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = hv;
  } else if (dtype == HEY_TENSOR_BF16) {
    uint16_t bv = hey_f32_to_bf16((float)fill_val);
    uint16_t *p = (uint16_t *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = bv;
  } else {
    int64_t iv = (int64_t)fill_val;
    int64_t *p = (int64_t *)t->storage->data;
    for (size_t i = 0; i < t->numel; i++) p[i] = iv;
  }
  return hey_llvm_box_value(hey_tensor_value_take(t));
}

HeyValue *hey_llvm_tensor_from_array_value(HeyValue *data_v, HeyValue *shape_v, HeyValue *dtype_v, HeyValue *dev_v) {
  hey_tensor_ensure_ops();
  uint8_t dtype = HEY_TENSOR_F64, dev = HEY_TENSOR_DEV_AUTO;
  if (!hey_tensor_parse_dtype(dtype_v, &dtype)) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_parse_device(dev_v, &dev)) return hey_llvm_box_value(hey_nil());

  uint8_t ndim = 0;
  int64_t shape[HEY_TENSOR_MAX_DIMS];
  if (shape_v && ((uintptr_t)shape_v & 1u) == 0u && shape_v->kind != HEY_NIL) {
    if (!hey_tensor_parse_shape(shape_v, &ndim, shape)) return hey_llvm_box_value(hey_nil());
  } else {
    if (!hey_tensor_infer_shape_rec(data_v, &ndim, shape)) {
      hey_runtime_error("tensor.from_array: could not infer shape from nested array");
      return hey_llvm_box_value(hey_nil());
    }
  }
  HeyTensor *t = hey_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) return hey_llvm_box_value(hey_nil());
  size_t cursor = 0;
  if (t->numel > 0) {
    if (!hey_tensor_flatten_array_rec(data_v, dtype, t->storage->data, &cursor, t->numel) || cursor != t->numel) {
      hey_tensor_release(t);
      hey_runtime_error("tensor.from_array: element count does not match shape or contains non-numeric values");
      return hey_llvm_box_value(hey_nil());
    }
  }
  if (!hey_tensor_check_finite_buffer(t)) {
    hey_tensor_release(t);
    return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_box_value(hey_tensor_value_take(t));
}

/* ----------------------------------------------------------------------------
 * Direct Result-returning binary Tensor loaders (v0.1.7)
 * ---------------------------------------------------------------------------- */

static int hey_tensor_try_parse_shape(HeyValue *shape_val, uint8_t *ndim_out, int64_t *shape_out,
                                      size_t *numel_out, const char **err_code, char *err_msg, size_t err_cap) {
  if (!shape_val || ((uintptr_t)shape_val & 1u) != 0u || shape_val->kind != HEY_ARRAY || !shape_val->as.array_value) {
    *err_code = "tensor_invalid_shape";
    snprintf(err_msg, err_cap, "%s", "tensor: shape must be an Array of non-negative integers");
    return 0;
  }
  HeyJsonArray *arr = shape_val->as.array_value;
  if (arr->count > HEY_TENSOR_MAX_DIMS) {
    *err_code = "tensor_invalid_shape";
    snprintf(err_msg, err_cap, "%s", "tensor: shape rank exceeds maximum (32)");
    return 0;
  }
  HeyArrayRepr repr = hey_json_array_repr(arr);
  for (size_t i = 0; i < arr->count; i++) {
    int64_t d = 0;
    if (repr == HEY_ARRAY_REPR_I64) {
      d = arr->storage.i64_items[i];
    } else if (repr == HEY_ARRAY_REPR_BOXED) {
      HeyValue elem = arr->storage.items[i];
      if (elem.kind != HEY_INT) {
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
  int64_t strides[HEY_TENSOR_MAX_DIMS];
  if (!hey_tensor_compute_row_major_strides(*ndim_out, shape_out, strides, numel_out)) {
    *err_code = "tensor_invalid_shape";
    snprintf(err_msg, err_cap, "%s", "tensor: shape element count overflows size_t");
    return 0;
  }
  return 1;
}

static int hey_tensor_try_parse_dense_dtype(const HeyValue *v, uint8_t *out,
                                            const char **err_code, char *err_msg, size_t err_cap) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == HEY_NIL) {
    *out = HEY_TENSOR_F64;
    return 1;
  }
  if (v->kind != HEY_STRING) {
    *err_code = "tensor_invalid_dtype";
    snprintf(err_msg, err_cap, "%s", "tensor: dtype must be a String ('f64', 'f32', 'i64', 'f16', or 'bf16')");
    return 0;
  }
  const char *s = hey_string_value_data(v);
  size_t n = hey_string_value_length(v);
  if (n == 3 && memcmp(s, "f64", 3) == 0) { *out = HEY_TENSOR_F64; return 1; }
  if (n == 3 && memcmp(s, "f32", 3) == 0) { *out = HEY_TENSOR_F32; return 1; }
  if (n == 3 && memcmp(s, "i64", 3) == 0) { *out = HEY_TENSOR_I64; return 1; }
  if (n == 3 && memcmp(s, "f16", 3) == 0) { *out = HEY_TENSOR_F16; return 1; }
  if (n == 4 && memcmp(s, "bf16", 4) == 0) { *out = HEY_TENSOR_BF16; return 1; }
  *err_code = "tensor_invalid_dtype";
  snprintf(err_msg, err_cap, "%s", "tensor: unsupported dense dtype (expected 'f64', 'f32', 'i64', 'f16', or 'bf16')");
  return 0;
}

static int hey_tensor_try_parse_device(const HeyValue *v, uint8_t *out,
                                       const char **err_code, char *err_msg, size_t err_cap) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == HEY_NIL) {
    *out = HEY_TENSOR_DEV_AUTO;
    return 1;
  }
  if (v->kind != HEY_STRING) {
    *err_code = "tensor_invalid_device";
    snprintf(err_msg, err_cap, "%s", "tensor: device must be a String ('auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
    return 0;
  }
  const char *s = hey_string_value_data(v);
  size_t n = hey_string_value_length(v);
  if (n == 4 && memcmp(s, "auto", 4) == 0) { *out = HEY_TENSOR_DEV_AUTO; return 1; }
  if (n == 3 && memcmp(s, "cpu", 3) == 0) { *out = HEY_TENSOR_DEV_CPU; return 1; }
  if (n == 6 && memcmp(s, "scalar", 6) == 0) { *out = HEY_TENSOR_DEV_SCALAR; return 1; }
  if ((n == 3 && memcmp(s, "gpu", 3) == 0) ||
      (n == 5 && memcmp(s, "metal", 5) == 0) ||
      (n == 4 && memcmp(s, "cuda", 4) == 0)) {
    hey_tensor_backends_ensure();
    if (n == 5 && memcmp(s, "metal", 5) == 0 && !hey_tb.metal_available) {
      *err_code = "tensor_device_unavailable";
      snprintf(err_msg, err_cap, "%s", "tensor: Device.metal() requested but Metal GPU backend is unavailable on this host");
      return 0;
    }
    if (n == 4 && memcmp(s, "cuda", 4) == 0 && !hey_tb.cuda_available) {
      *err_code = "tensor_device_unavailable";
      snprintf(err_msg, err_cap, "%s", "tensor: Device.cuda() requested but CUDA GPU backend is unavailable on this host");
      return 0;
    }
    if (!hey_tensor_gpu_available()) {
      *err_code = "tensor_device_unavailable";
      snprintf(err_msg, err_cap, "%s", "tensor: Device.gpu() requested but no GPU backend (Metal/CUDA) is available on this host");
      return 0;
    }
    *out = HEY_TENSOR_DEV_GPU;
    return 1;
  }
  *err_code = "tensor_invalid_device";
  snprintf(err_msg, err_cap, "%s", "tensor: unknown device (expected 'auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
  return 0;
}

static int hey_tensor_buffer_is_finite_quiet(const HeyTensor *t) {
  if (t->dtype == HEY_TENSOR_I64 || t->numel == 0u) return 1;
  if (t->dtype == HEY_TENSOR_F64) {
    return hey_tensor_all_finite_f64((const double *)t->storage->data + t->offset, t->numel);
  }
  if (t->dtype == HEY_TENSOR_F32) {
    return hey_tensor_all_finite_f32((const float *)t->storage->data + t->offset, t->numel);
  }
  if (t->dtype == HEY_TENSOR_F16) {
    return hey_tensor_all_finite_u16_mask((const uint16_t *)t->storage->data + t->offset, t->numel, 0x7C00u);
  }
  if (t->dtype == HEY_TENSOR_BF16) {
    return hey_tensor_all_finite_u16_mask((const uint16_t *)t->storage->data + t->offset, t->numel, 0x7F80u);
  }
  return 1;
}

HeyValue *hey_llvm_tensor_from_bytes_value(HeyValue *bytes_v, HeyValue *shape_v, HeyValue *dtype_v, HeyValue *dev_v) {
  hey_tensor_ensure_ops();
  const char *err_code = "tensor_invalid_input";
  char err_msg[256];
  err_msg[0] = '\0';

  if (!bytes_v || ((uintptr_t)bytes_v & 1u) != 0u || bytes_v->kind != HEY_BYTES) {
    return hey_llvm_box_value(hey_result_error_cstr("tensor_invalid_bytes", "tensor.from_bytes: expected Bytes buffer"));
  }
  uint8_t dtype = HEY_TENSOR_F64, dev = HEY_TENSOR_DEV_AUTO, ndim = 0;
  int64_t shape[HEY_TENSOR_MAX_DIMS];
  size_t numel = 0u;
  if (!hey_tensor_try_parse_dense_dtype(dtype_v, &dtype, &err_code, err_msg, sizeof(err_msg))) {
    return hey_llvm_box_value(hey_result_error_cstr(err_code, err_msg));
  }
  if (!hey_tensor_try_parse_device(dev_v, &dev, &err_code, err_msg, sizeof(err_msg))) {
    return hey_llvm_box_value(hey_result_error_cstr(err_code, err_msg));
  }
  if (!hey_tensor_try_parse_shape(shape_v, &ndim, shape, &numel, &err_code, err_msg, sizeof(err_msg))) {
    return hey_llvm_box_value(hey_result_error_cstr(err_code, err_msg));
  }

  size_t elem_sz = hey_tensor_dtype_size(dtype);
  if (elem_sz == 0u || numel > SIZE_MAX / elem_sz) {
    return hey_llvm_box_value(hey_result_error_cstr("tensor_invalid_shape", "tensor.from_bytes: byte size overflows size_t"));
  }
  size_t expected_bytes = numel * elem_sz;
  size_t actual_bytes = hey_bytes_value_length(bytes_v);
  if (actual_bytes != expected_bytes) {
    snprintf(err_msg, sizeof(err_msg),
             "tensor.from_bytes: expected %zu bytes for shape/dtype '%s', got %zu bytes",
             expected_bytes, hey_tensor_dtype_name(dtype), actual_bytes);
    return hey_llvm_box_value(hey_result_error_cstr("tensor_byte_length_mismatch", err_msg));
  }

  HeyTensor *t = hey_tensor_alloc_new(ndim, shape, dtype, dev, 0);
  if (!t) {
    return hey_llvm_box_value(hey_result_error_cstr("tensor_alloc_failed", "tensor.from_bytes: allocation failed"));
  }
  if (expected_bytes > 0u) {
    const unsigned char *src = hey_bytes_value_data(bytes_v);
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
  if (!hey_tensor_buffer_is_finite_quiet(t)) {
    hey_tensor_release(t);
    return hey_llvm_box_value(hey_result_error_cstr("tensor_non_finite",
                                                    "tensor.from_bytes: buffer contains non-finite value (NaN or Inf)"));
  }
  return hey_llvm_box_value(hey_result_ok_take(hey_tensor_value_take(t)));
}

HeyValue *hey_llvm_tensor_to_bytes_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "to_bytes");
  if (!t) return hey_llvm_box_value(hey_nil());
  if (hey_tensor_is_quant_dtype(t->dtype)) {
    hey_runtime_error("tensor.to_bytes does not support quantized dtypes (dequantize first)");
    return hey_llvm_box_value(hey_nil());
  }
  if (!hey_tensor_check_finite_buffer(t)) return hey_llvm_box_value(hey_nil());
  size_t elem_sz = hey_tensor_dtype_size(t->dtype);
  size_t byte_len = t->numel * elem_sz;
  if (byte_len == 0u) {
    return hey_llvm_box_value(hey_bytes_from_parts((const unsigned char *)"", 0u));
  }
  HeyTensor *contig = t->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(t, t->dtype, HEY_TENSOR_DEV_CPU);
  const HeyTensor *src_t = contig ? contig : t;
  const unsigned char *src = (const unsigned char *)src_t->storage->data + src_t->offset * elem_sz;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  unsigned char *tmp = (unsigned char *)hey_xmalloc(byte_len);
  for (size_t i = 0; i < src_t->numel; i++) {
    for (size_t b = 0; b < elem_sz; b++) {
      tmp[i * elem_sz + b] = src[i * elem_sz + (elem_sz - 1u - b)];
    }
  }
  HeyValue out = hey_bytes_from_parts(tmp, byte_len);
  free(tmp);
#else
  HeyValue out = hey_bytes_from_parts(src, byte_len);
#endif
  if (contig) hey_tensor_release(contig);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_tensor_to_array_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "to_array");
  if (!t) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_check_finite_buffer(t)) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_to_array_rec(t, 0, t->offset));
}

HeyValue *hey_llvm_tensor_to_flat_array_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "to_flat_array");
  if (!t) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_check_finite_buffer(t)) return hey_llvm_box_value(hey_nil());
  HeyJsonArray *arr = hey_json_array_new();
  if (t->numel > 0) {
    if (t->dtype == HEY_TENSOR_I64) {
      hey_json_array_resize_storage(arr, t->numel, HEY_ARRAY_REPR_I64);
      int64_t *dst = arr->storage.i64_items;
      if (t->is_contiguous) memcpy(dst, (const int64_t *)t->storage->data + t->offset, t->numel * sizeof(int64_t));
      else for (size_t i = 0; i < t->numel; i++) dst[i] = hey_tensor_read_elem_i64(t, hey_tensor_logical_to_storage_index(t, i));
      arr->count = t->numel;
    } else {
      hey_json_array_resize_storage(arr, t->numel, HEY_ARRAY_REPR_F64);
      double *dst = arr->storage.f64_items;
      if (t->is_contiguous && t->dtype == HEY_TENSOR_F64) {
        memcpy(dst, (const double *)t->storage->data + t->offset, t->numel * sizeof(double));
      } else {
        for (size_t i = 0; i < t->numel; i++) dst[i] = hey_tensor_read_elem_f64(t, hey_tensor_logical_to_storage_index(t, i));
      }
      arr->count = t->numel;
    }
  }
  return hey_llvm_box_value(hey_json_array_value_take(arr));
}

HeyValue *hey_llvm_tensor_at_value(HeyValue *t_v, HeyValue *indices_v) {
  HeyTensor *t = hey_tensor_require(t_v, "at");
  if (!t) return hey_llvm_box_value(hey_nil());
  uint8_t ndim = 0;
  int64_t idx[HEY_TENSOR_MAX_DIMS];
  if (!hey_tensor_parse_shape(indices_v, &ndim, idx) || ndim != t->ndim) {
    hey_runtime_error("tensor.at: indices rank must match tensor ndim");
    return hey_llvm_box_value(hey_nil());
  }
  int64_t off = (int64_t)t->offset;
  for (uint8_t d = 0; d < ndim; d++) {
    if (idx[d] < 0 || idx[d] >= t->shape[d]) {
      hey_runtime_fail(HEY_FAILURE_INDEX, "tensor.at: index out of bounds");
      return hey_llvm_box_value(hey_nil());
    }
    off += idx[d] * t->strides[d];
  }
  if (t->dtype == HEY_TENSOR_I64) return hey_llvm_box_value(hey_int((long)((const int64_t *)t->storage->data)[(size_t)off]));
  return hey_llvm_box_value(hey_float(hey_tensor_read_elem_f64(t, (size_t)off)));
}

HeyValue *hey_llvm_tensor_set_at_value(HeyValue *t_v, HeyValue *indices_v, double val) {
  HeyTensor *t = hey_tensor_require(t_v, "set_at");
  if (!t) return hey_llvm_box_value(hey_nil());
  if (t->dtype != HEY_TENSOR_I64 && !isfinite(val)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor.set_at: non-finite Float value");
    return hey_llvm_box_value(hey_nil());
  }
  uint8_t ndim = 0;
  int64_t idx[HEY_TENSOR_MAX_DIMS];
  if (!hey_tensor_parse_shape(indices_v, &ndim, idx) || ndim != t->ndim) {
    hey_runtime_error("tensor.set_at: indices rank must match tensor ndim");
    return hey_llvm_box_value(hey_nil());
  }
  for (uint8_t d = 0; d < ndim; d++) {
    if (idx[d] < 0 || idx[d] >= t->shape[d]) {
      hey_runtime_fail(HEY_FAILURE_INDEX, "tensor.set_at: index out of bounds");
      return hey_llvm_box_value(hey_nil());
    }
  }
  HeyTensor *copy = hey_tensor_make_contiguous_copy(t, t->dtype, t->device_pref);
  if (!copy) return hey_llvm_box_value(hey_nil());
  int64_t off = 0;
  for (uint8_t d = 0; d < ndim; d++) off += idx[d] * copy->strides[d];
  hey_tensor_write_elem_f64(copy, (size_t)off, val);
  return hey_llvm_box_value(hey_tensor_value_take(copy));
}

HeyValue *hey_llvm_tensor_shape_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "shape");
  if (!t) return hey_llvm_box_value(hey_nil());
  HeyJsonArray *arr = hey_json_array_new();
  for (uint8_t d = 0; d < t->ndim; d++) hey_json_array_append_take(arr, hey_int((long)t->shape[d]));
  return hey_llvm_box_value(hey_json_array_value_take(arr));
}

HeyValue *hey_llvm_tensor_strides_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "strides");
  if (!t) return hey_llvm_box_value(hey_nil());
  HeyJsonArray *arr = hey_json_array_new();
  for (uint8_t d = 0; d < t->ndim; d++) hey_json_array_append_take(arr, hey_int((long)t->strides[d]));
  return hey_llvm_box_value(hey_json_array_value_take(arr));
}

HeyValue *hey_llvm_tensor_dtype_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "dtype");
  if (!t) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_string(hey_tensor_dtype_name(t->dtype)));
}

HeyValue *hey_llvm_tensor_device_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "device");
  if (!t) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_string(hey_tensor_device_name(t->device_pref)));
}

int64_t hey_llvm_tensor_numel_i64(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "numel");
  return t ? (int64_t)t->numel : 0;
}

int64_t hey_llvm_tensor_ndim_i64(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "ndim");
  return t ? (int64_t)t->ndim : 0;
}

int64_t hey_llvm_tensor_nbytes_i64(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "nbytes");
  if (!t || !t->storage) return 0;
  return (int64_t)(t->storage->byte_len + t->storage->q_scales_byte_len);
}

HeyValue *hey_llvm_tensor_to_device_value(HeyValue *t_v, HeyValue *dev_v) {
  HeyTensor *t = hey_tensor_require(t_v, "to_device");
  if (!t) return hey_llvm_box_value(hey_nil());
  uint8_t dev = HEY_TENSOR_DEV_AUTO;
  if (!hey_tensor_parse_device(dev_v, &dev)) return hey_llvm_box_value(hey_nil());
  HeyTensor *copy = hey_tensor_make_contiguous_copy(t, t->dtype, dev);
  return hey_llvm_box_value(hey_tensor_value_take(copy));
}

HeyValue *hey_llvm_tensor_to_dtype_value(HeyValue *t_v, HeyValue *dtype_v) {
  HeyTensor *t = hey_tensor_require(t_v, "to_dtype");
  if (!t) return hey_llvm_box_value(hey_nil());
  uint8_t dtype = HEY_TENSOR_F64;
  if (!hey_tensor_parse_dtype(dtype_v, &dtype)) return hey_llvm_box_value(hey_nil());
  HeyTensor *copy = hey_tensor_make_contiguous_copy(t, dtype, t->device_pref);
  return hey_llvm_box_value(hey_tensor_value_take(copy));
}

/* O(1) Zero-Copy Reshape View (when contiguous). */
HeyValue *hey_llvm_tensor_reshape_value(HeyValue *t_v, HeyValue *shape_v) {
  HeyTensor *t = hey_tensor_require(t_v, "reshape");
  if (!t) return hey_llvm_box_value(hey_nil());
  uint8_t ndim = 0;
  int64_t shape[HEY_TENSOR_MAX_DIMS];
  if (!hey_tensor_parse_shape(shape_v, &ndim, shape)) return hey_llvm_box_value(hey_nil());
  int64_t strides[HEY_TENSOR_MAX_DIMS];
  size_t numel = 1u;
  if (!hey_tensor_compute_row_major_strides(ndim, shape, strides, &numel) || numel != t->numel) {
    hey_runtime_error("tensor.reshape: new shape element count does not match tensor numel");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *src_contig = t->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(t, t->dtype, t->device_pref);
  const HeyTensor *base = src_contig ? src_contig : t;
  HeyTensor *view = (HeyTensor *)hey_xmalloc(sizeof(HeyTensor));
  atomic_init(&view->refs, 1u);
  view->storage = base->storage;
  hey_tensor_storage_retain(view->storage);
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
  for (uint8_t i = ndim; i < HEY_TENSOR_MAX_DIMS; i++) { view->shape[i] = 0; view->strides[i] = 0; }
  hey_tensor_release(src_contig);
  return hey_llvm_box_value(hey_tensor_value_take(view));
}

/* O(1) Zero-Copy Transpose View (swaps dim0 and dim1). */
HeyValue *hey_llvm_tensor_transpose_value(HeyValue *t_v, int64_t dim0, int64_t dim1) {
  HeyTensor *t = hey_tensor_require(t_v, "transpose");
  if (!t) return hey_llvm_box_value(hey_nil());
  if (t->ndim < 2) {
    hey_tensor_retain(t);
    return hey_llvm_box_value(hey_tensor_value_take(t));
  }
  if (dim0 < 0) dim0 += (int64_t)t->ndim;
  if (dim1 < 0) dim1 += (int64_t)t->ndim;
  if (dim0 < 0 || dim0 >= (int64_t)t->ndim || dim1 < 0 || dim1 >= (int64_t)t->ndim) {
    hey_runtime_error("tensor.transpose: dimension index out of range");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *view = (HeyTensor *)hey_xmalloc(sizeof(HeyTensor));
  atomic_init(&view->refs, 1u);
  view->storage = t->storage;
  hey_tensor_storage_retain(view->storage);
  view->dtype = t->dtype;
  view->device_pref = t->device_pref;
  view->ndim = t->ndim;
  view->offset = t->offset;
  view->numel = t->numel;
  for (uint8_t i = 0; i < HEY_TENSOR_MAX_DIMS; i++) {
    view->shape[i] = t->shape[i];
    view->strides[i] = t->strides[i];
  }
  int64_t tmp_s = view->shape[dim0]; view->shape[dim0] = view->shape[dim1]; view->shape[dim1] = tmp_s;
  int64_t tmp_st = view->strides[dim0]; view->strides[dim0] = view->strides[dim1]; view->strides[dim1] = tmp_st;
  view->is_contiguous = (uint8_t)hey_tensor_check_contiguous(view->ndim, view->shape, view->strides);
  return hey_llvm_box_value(hey_tensor_value_take(view));
}

HeyValue *hey_llvm_tensor_contiguous_value(HeyValue *t_v) {
  HeyTensor *t = hey_tensor_require(t_v, "contiguous");
  if (!t) return hey_llvm_box_value(hey_nil());
  if (t->is_contiguous && t->offset == 0) {
    hey_tensor_retain(t);
    return hey_llvm_box_value(hey_tensor_value_take(t));
  }
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_make_contiguous_copy(t, t->dtype, t->device_pref)));
}

HeyValue *hey_llvm_tensor_matmul_value(HeyValue *a_v, HeyValue *b_v) {
  HeyTensor *a = hey_tensor_require(a_v, "matmul");
  HeyTensor *b = hey_tensor_require(b_v, "matmul");
  if (!a || !b) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_matmul_core(a, b, 1.0)));
}

HeyValue *hey_llvm_tensor_matmul_pipelined_value(HeyValue *a_v, HeyValue *b_v, int64_t repeats) {
  HeyTensor *a = hey_tensor_require(a_v, "matmul_pipelined");
  HeyTensor *b = hey_tensor_require(b_v, "matmul_pipelined");
  if (!a || !b) return hey_llvm_box_value(hey_nil());
  if (repeats < 1) repeats = 1;
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_matmul_core_ex(a, b, 1.0, (size_t)repeats)));
}

HeyValue *hey_llvm_tensor_add_value(HeyValue *a_v, HeyValue *b_v) {
  HeyTensor *a = hey_tensor_require(a_v, "add");
  HeyTensor *b = hey_tensor_require(b_v, "add");
  if (!a || !b) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_binop_core(a, b, 0)));
}

HeyValue *hey_llvm_tensor_sub_value(HeyValue *a_v, HeyValue *b_v) {
  HeyTensor *a = hey_tensor_require(a_v, "sub");
  HeyTensor *b = hey_tensor_require(b_v, "sub");
  if (!a || !b) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_binop_core(a, b, 1)));
}

HeyValue *hey_llvm_tensor_mul_value(HeyValue *a_v, HeyValue *b_v) {
  HeyTensor *a = hey_tensor_require(a_v, "mul");
  HeyTensor *b = hey_tensor_require(b_v, "mul");
  if (!a || !b) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_binop_core(a, b, 2)));
}

HeyValue *hey_llvm_tensor_scale_value(HeyValue *a_v, double scalar) {
  HeyTensor *a = hey_tensor_require(a_v, "scale");
  if (!a) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_scale_core(a, scalar)));
}

double hey_llvm_tensor_sum_f64(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "sum");
  if (!a || a->numel == 0) return 0.0;
  double total = 0.0;
  if (a->is_contiguous) {
    if (a->dtype == HEY_TENSOR_F64) {
      const double *p = (const double *)a->storage->data + a->offset;
#if defined(__APPLE__)
      if (a->device_pref != HEY_TENSOR_DEV_SCALAR && hey_tb.vdsp_sve_d) {
        hey_tb.vdsp_sve_d(p, 1, &total, (unsigned long)a->numel);
      } else
#endif
      {
        for (size_t i = 0; i < a->numel; i++) total += p[i];
      }
    } else if (a->dtype == HEY_TENSOR_F32) {
      const float *p = (const float *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)p[i];
    } else if (a->dtype == HEY_TENSOR_F16) {
      const uint16_t *p = (const uint16_t *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)hey_f16_to_f32(p[i]);
    } else if (a->dtype == HEY_TENSOR_BF16) {
      const uint16_t *p = (const uint16_t *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)hey_bf16_to_f32(p[i]);
    } else {
      const int64_t *p = (const int64_t *)a->storage->data + a->offset;
      for (size_t i = 0; i < a->numel; i++) total += (double)p[i];
    }
  } else {
    for (size_t i = 0; i < a->numel; i++) {
      total += hey_tensor_read_elem_f64(a, hey_tensor_logical_to_storage_index(a, i));
    }
  }
  if (!isfinite(total)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor.sum produced infinity or NaN");
    return 0.0;
  }
  return total;
}

double hey_llvm_tensor_mean_f64(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "mean");
  if (!a || a->numel == 0) return 0.0;
  return hey_llvm_tensor_sum_f64(a_v) / (double)a->numel;
}

double hey_llvm_tensor_max_abs_diff_f64(HeyValue *a_v, HeyValue *b_v) {
  HeyTensor *a = hey_tensor_require(a_v, "max_abs_diff");
  HeyTensor *b = hey_tensor_require(b_v, "max_abs_diff");
  if (!a || !b) return 0.0;
  if (!hey_tensor_same_shape(a, b)) {
    hey_runtime_error("tensor.max_abs_diff: shape mismatch");
    return 0.0;
  }
  double best = 0.0;
  for (size_t i = 0; i < a->numel; i++) {
    double va = hey_tensor_read_elem_f64(a, hey_tensor_logical_to_storage_index(a, i));
    double vb = hey_tensor_read_elem_f64(b, hey_tensor_logical_to_storage_index(b, i));
    double d = fabs(va - vb);
    if (d > best) best = d;
  }
  return best;
}

HeyValue *hey_llvm_tensor_relu_value(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "relu");
  if (!a) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_relu_core_dev(a, HEY_TENSOR_DEV_AUTO)));
}

HeyValue *hey_llvm_tensor_relu_backward_value(HeyValue *grad_v, HeyValue *x_v) {
  HeyTensor *g = hey_tensor_require(grad_v, "relu_backward");
  HeyTensor *x = hey_tensor_require(x_v, "relu_backward");
  if (!g || !x) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(g, x) || g->dtype != x->dtype) {
    hey_runtime_error("tensor.relu_backward: shape/dtype mismatch");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  for (size_t i = 0; i < g->numel; i++) {
    double xv = hey_tensor_read_elem_f64(x, hey_tensor_logical_to_storage_index(x, i));
    double gv = hey_tensor_read_elem_f64(g, hey_tensor_logical_to_storage_index(g, i));
    double r = (xv > 0.0) ? gv : 0.0;
    if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[i] = (float)r;
    else if (out->dtype == HEY_TENSOR_F64) ((double *)out->storage->data)[i] = r;
    else ((int64_t *)out->storage->data)[i] = (int64_t)r;
  }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

HeyValue *hey_llvm_tensor_gelu_value(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "gelu");
  if (!a || a->dtype == HEY_TENSOR_I64) {
    if (a) hey_runtime_error("tensor.gelu expects a floating-point tensor");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  const double c0 = 0.7978845608028654; /* sqrt(2/pi) */
  const double c1 = 0.044715;
  for (size_t i = 0; i < a->numel; i++) {
    double x = hey_tensor_read_elem_f64(a, hey_tensor_logical_to_storage_index(a, i));
    double u = c0 * (x + c1 * x * x * x);
    double y = 0.5 * x * (1.0 + tanh(u));
    hey_tensor_write_elem_f64(out, i, y);
  }
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

HeyValue *hey_llvm_tensor_gelu_backward_value(HeyValue *grad_v, HeyValue *x_v) {
  HeyTensor *g = hey_tensor_require(grad_v, "gelu_backward");
  HeyTensor *x = hey_tensor_require(x_v, "gelu_backward");
  if (!g || !x) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(g, x) || g->dtype != x->dtype || g->dtype == HEY_TENSOR_I64) {
    hey_runtime_error("tensor.gelu_backward: floating-point shape/dtype mismatch");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  const double c0 = 0.7978845608028654;
  const double c1 = 0.044715;
  for (size_t i = 0; i < g->numel; i++) {
    double xv = hey_tensor_read_elem_f64(x, hey_tensor_logical_to_storage_index(x, i));
    double gv = hey_tensor_read_elem_f64(g, hey_tensor_logical_to_storage_index(g, i));
    double u = c0 * (xv + c1 * xv * xv * xv);
    double t = tanh(u);
    double sech2 = 1.0 - t * t;
    double du_dx = c0 * (1.0 + 3.0 * c1 * xv * xv);
    double dy_dx = 0.5 * (1.0 + t) + 0.5 * xv * sech2 * du_dx;
    double r = gv * dy_dx;
    if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[i] = (float)r;
    else ((double *)out->storage->data)[i] = r;
  }
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

HeyValue *hey_llvm_tensor_softmax_value(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "softmax");
  if (!a) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_softmax_core(a)));
}

HeyValue *hey_llvm_tensor_softmax_backward_value(HeyValue *grad_v, HeyValue *probs_v) {
  HeyTensor *g = hey_tensor_require(grad_v, "softmax_backward");
  HeyTensor *p = hey_tensor_require(probs_v, "softmax_backward");
  if (!g || !p) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(g, p) || g->dtype != p->dtype || g->dtype == HEY_TENSOR_I64 || g->ndim == 0) {
    hey_runtime_error("tensor.softmax_backward: floating-point shape/dtype mismatch");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  HeyTensor *gc = g->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(g, g->dtype, g->device_pref);
  HeyTensor *pc = p->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(p, p->dtype, p->device_pref);
  const HeyTensor *ug = gc ? gc : g;
  const HeyTensor *up = pc ? pc : p;
  size_t cols = (size_t)g->shape[g->ndim - 1];
  size_t rows = (cols > 0) ? (g->numel / cols) : 0u;
  for (size_t r = 0; r < rows; r++) {
    double dot = 0.0;
    for (size_t c = 0; c < cols; c++) {
      dot += hey_tensor_read_elem_f64(ug, ug->offset + r * cols + c) *
             hey_tensor_read_elem_f64(up, up->offset + r * cols + c);
    }
    for (size_t c = 0; c < cols; c++) {
      double gv = hey_tensor_read_elem_f64(ug, ug->offset + r * cols + c);
      double pv = hey_tensor_read_elem_f64(up, up->offset + r * cols + c);
      double dx = pv * (gv - dot);
      if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[r * cols + c] = (float)dx;
      else ((double *)out->storage->data)[r * cols + c] = dx;
    }
  }
  hey_tensor_release(gc);
  hey_tensor_release(pc);
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

HeyValue *hey_llvm_tensor_layer_norm_value(HeyValue *a_v, double eps) {
  HeyTensor *a = hey_tensor_require(a_v, "layer_norm");
  if (!a) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_layer_norm_core(a, eps)));
}

HeyValue *hey_llvm_tensor_layer_norm_backward_value(HeyValue *grad_v, HeyValue *x_v, double eps) {
  HeyTensor *g = hey_tensor_require(grad_v, "layer_norm_backward");
  HeyTensor *x = hey_tensor_require(x_v, "layer_norm_backward");
  if (!g || !x) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(g, x) || g->dtype != x->dtype || g->dtype == HEY_TENSOR_I64 || g->ndim == 0) {
    hey_runtime_error("tensor.layer_norm_backward: floating-point shape/dtype mismatch");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(g->ndim, g->shape, g->dtype, g->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  HeyTensor *gc = g->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(g, g->dtype, g->device_pref);
  HeyTensor *xc = x->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(x, x->dtype, x->device_pref);
  const HeyTensor *ug = gc ? gc : g;
  const HeyTensor *ux = xc ? xc : x;
  size_t cols = (size_t)g->shape[g->ndim - 1];
  size_t rows = (cols > 0) ? (g->numel / cols) : 0u;
  for (size_t r = 0; r < rows; r++) {
    double mean = 0.0;
    for (size_t c = 0; c < cols; c++) mean += hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c);
    mean /= (double)cols;
    double var = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double d = hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) - mean;
      var += d * d;
    }
    var /= (double)cols;
    double inv_std = 1.0 / sqrt(var + eps);
    double sum_g = 0.0, sum_gx = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double gv = hey_tensor_read_elem_f64(ug, ug->offset + r * cols + c);
      double xhat = (hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) - mean) * inv_std;
      sum_g += gv;
      sum_gx += gv * xhat;
    }
    double inv_n = 1.0 / (double)cols;
    for (size_t c = 0; c < cols; c++) {
      double gv = hey_tensor_read_elem_f64(ug, ug->offset + r * cols + c);
      double xhat = (hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) - mean) * inv_std;
      double dx = inv_std * (gv - inv_n * sum_g - inv_n * xhat * sum_gx);
      if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[r * cols + c] = (float)dx;
      else ((double *)out->storage->data)[r * cols + c] = dx;
    }
  }
  hey_tensor_release(gc);
  hey_tensor_release(xc);
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

/* Batched Scaled Dot-Product Attention: Q, K, V are [B, T, D] (or 2D [T, D]).
 * Returns {output: Tensor, weights: Tensor}. */
HeyValue *hey_llvm_tensor_batched_attention_value(HeyValue *q_v, HeyValue *k_v, HeyValue *v_v, int64_t causal) {
  HeyTensor *q = hey_tensor_require(q_v, "batched_attention");
  HeyTensor *k = hey_tensor_require(k_v, "batched_attention");
  HeyTensor *v = hey_tensor_require(v_v, "batched_attention");
  if (!q || !k || !v) return hey_llvm_box_value(hey_nil());
  if ((q->ndim != 2 && q->ndim != 3) || q->ndim != k->ndim || q->ndim != v->ndim ||
      q->dtype != k->dtype || q->dtype != v->dtype || q->dtype == HEY_TENSOR_I64) {
    hey_runtime_error("tensor.batched_attention expects matching 2D [T,D] or 3D [B,T,D] float tensors");
    return hey_llvm_box_value(hey_nil());
  }
  size_t batch = (q->ndim == 3) ? (size_t)q->shape[0] : 1u;
  size_t Tq = (size_t)q->shape[q->ndim - 2];
  size_t D = (size_t)q->shape[q->ndim - 1];
  size_t Tk = (size_t)k->shape[k->ndim - 2];
  size_t Dv = (size_t)v->shape[v->ndim - 1];
  if ((size_t)k->shape[k->ndim - 1] != D || (size_t)v->shape[v->ndim - 2] != Tk ||
      (q->ndim == 3 && (k->shape[0] != q->shape[0] || v->shape[0] != q->shape[0]))) {
    hey_runtime_error("tensor.batched_attention dimension mismatch");
    return hey_llvm_box_value(hey_nil());
  }

  uint8_t dev = q->device_pref;
  /* Transpose K on last two dims (zero-copy view -> contiguous if 3D). */
  int64_t kt_shape[3];
  HeyTensor *kt = NULL;
  if (q->ndim == 2) {
    kt_shape[0] = (int64_t)D; kt_shape[1] = (int64_t)Tk;
  } else {
    kt_shape[0] = (int64_t)batch; kt_shape[1] = (int64_t)D; kt_shape[2] = (int64_t)Tk;
  }
  kt = hey_tensor_alloc_new(q->ndim, kt_shape, k->dtype, dev, 0);
  if (!kt) return hey_llvm_box_value(hey_nil());
  HeyTensor *kc = k->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(k, k->dtype, dev);
  const HeyTensor *uk = kc ? kc : k;
  for (size_t b = 0; b < batch; b++) {
    for (size_t t = 0; t < Tk; t++) {
      for (size_t d = 0; d < D; d++) {
        size_t sidx = uk->offset + b * Tk * D + t * D + d;
        size_t didx = b * D * Tk + d * Tk + t;
        if (k->dtype == HEY_TENSOR_F32) ((float *)kt->storage->data)[didx] = ((const float *)uk->storage->data)[sidx];
        else ((double *)kt->storage->data)[didx] = ((const double *)uk->storage->data)[sidx];
      }
    }
  }
  hey_tensor_release(kc);

  double scale = (D > 0) ? (1.0 / sqrt((double)D)) : 1.0;
  HeyTensor *scores = hey_tensor_matmul_core(q, kt, scale);
  hey_tensor_release(kt);
  if (!scores) return hey_llvm_box_value(hey_nil());

  /* Apply causal mask cleanly without nil boxing (Guardrail #3). */
  if (causal) {
    for (size_t b = 0; b < batch; b++) {
      for (size_t r = 0; r < Tq; r++) {
        for (size_t c = r + 1; c < Tk; c++) {
          size_t idx = b * Tq * Tk + r * Tk + c;
          if (scores->dtype == HEY_TENSOR_F32) ((float *)scores->storage->data)[idx] = -1.0e9f;
          else ((double *)scores->storage->data)[idx] = -1.0e9;
        }
      }
    }
  }

  HeyTensor *weights = hey_tensor_softmax_core(scores);
  hey_tensor_release(scores);
  if (!weights) return hey_llvm_box_value(hey_nil());

  /* Zero exact upper-triangle weights under causal mask so causal_weights[0][1] == 0.0 exactly. */
  if (causal) {
    for (size_t b = 0; b < batch; b++) {
      for (size_t r = 0; r < Tq; r++) {
        for (size_t c = r + 1; c < Tk; c++) {
          size_t idx = b * Tq * Tk + r * Tk + c;
          if (weights->dtype == HEY_TENSOR_F32) ((float *)weights->storage->data)[idx] = 0.0f;
          else ((double *)weights->storage->data)[idx] = 0.0;
        }
      }
    }
  }

  (void)Dv;
  HeyTensor *output = hey_tensor_matmul_core(weights, v, 1.0);
  if (!output) {
    hey_tensor_release(weights);
    return hey_llvm_box_value(hey_nil());
  }

  HeyJsonObject *res = hey_json_object_new();
  hey_json_object_set_take(res, "output", hey_tensor_value_take(output));
  hey_json_object_set_take(res, "weights", hey_tensor_value_take(weights));
  return hey_llvm_box_value(hey_json_value_take(res));
}

/* Reverse-mode autograd for batched scaled dot-product attention.
 * Returns {dq, dk, dv}. */
HeyValue *hey_llvm_tensor_batched_attention_backward_value(HeyValue *grad_v, HeyValue *q_v, HeyValue *k_v, HeyValue *v_v, HeyValue *w_v) {
  HeyTensor *grad = hey_tensor_require(grad_v, "attention_backward");
  HeyTensor *q = hey_tensor_require(q_v, "attention_backward");
  HeyTensor *k = hey_tensor_require(k_v, "attention_backward");
  HeyTensor *v = hey_tensor_require(v_v, "attention_backward");
  HeyTensor *w = hey_tensor_require(w_v, "attention_backward");
  if (!grad || !q || !k || !v || !w) return hey_llvm_box_value(hey_nil());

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
  HeyTensor *wt = hey_tensor_alloc_new(q->ndim, wt_shape, w->dtype, dev, 0);
  HeyTensor *wc = w->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(w, w->dtype, dev);
  const HeyTensor *uw = wc ? wc : w;
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tq; r++) {
      for (size_t c = 0; c < Tk; c++) {
        size_t s = uw->offset + b * Tq * Tk + r * Tk + c;
        size_t d = b * Tk * Tq + c * Tq + r;
        if (w->dtype == HEY_TENSOR_F32) ((float *)wt->storage->data)[d] = ((const float *)uw->storage->data)[s];
        else ((double *)wt->storage->data)[d] = ((const double *)uw->storage->data)[s];
      }
    }
  }
  hey_tensor_release(wc);
  HeyTensor *dv = hey_tensor_matmul_core(wt, grad, 1.0);
  hey_tensor_release(wt);
  if (!dv) return hey_llvm_box_value(hey_nil());

  /* 2. dW = grad @ V^T */
  int64_t vt_shape[3];
  if (q->ndim == 2) { vt_shape[0] = (int64_t)Dv; vt_shape[1] = (int64_t)Tk; }
  else { vt_shape[0] = (int64_t)batch; vt_shape[1] = (int64_t)Dv; vt_shape[2] = (int64_t)Tk; }
  HeyTensor *vt = hey_tensor_alloc_new(q->ndim, vt_shape, v->dtype, dev, 0);
  HeyTensor *vc = v->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(v, v->dtype, dev);
  const HeyTensor *uv = vc ? vc : v;
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tk; r++) {
      for (size_t c = 0; c < Dv; c++) {
        size_t s = uv->offset + b * Tk * Dv + r * Dv + c;
        size_t d = b * Dv * Tk + c * Tk + r;
        if (v->dtype == HEY_TENSOR_F32) ((float *)vt->storage->data)[d] = ((const float *)uv->storage->data)[s];
        else ((double *)vt->storage->data)[d] = ((const double *)uv->storage->data)[s];
      }
    }
  }
  hey_tensor_release(vc);
  HeyTensor *dw = hey_tensor_matmul_core(grad, vt, 1.0);
  hey_tensor_release(vt);
  if (!dw) { hey_tensor_release(dv); return hey_llvm_box_value(hey_nil()); }

  /* 3. dScores = softmax_backward(dW, W) * scale */
  HeyTensor *dscores = hey_tensor_alloc_new(w->ndim, w->shape, w->dtype, dev, 0);
  HeyTensor *wc2 = w->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(w, w->dtype, dev);
  const HeyTensor *uw2 = wc2 ? wc2 : w;
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tq; r++) {
      double dot = 0.0;
      for (size_t c = 0; c < Tk; c++) {
        size_t idx = b * Tq * Tk + r * Tk + c;
        dot += hey_tensor_read_elem_f64(dw, idx) * hey_tensor_read_elem_f64(uw2, uw2->offset + idx);
      }
      for (size_t c = 0; c < Tk; c++) {
        size_t idx = b * Tq * Tk + r * Tk + c;
        double pv = hey_tensor_read_elem_f64(uw2, uw2->offset + idx);
        double gv = hey_tensor_read_elem_f64(dw, idx);
        double ds = pv * (gv - dot) * scale;
        if (dscores->dtype == HEY_TENSOR_F32) ((float *)dscores->storage->data)[idx] = (float)ds;
        else ((double *)dscores->storage->data)[idx] = ds;
      }
    }
  }
  hey_tensor_release(wc2);
  hey_tensor_release(dw);

  /* 4. dQ = dScores @ K */
  HeyTensor *dq = hey_tensor_matmul_core(dscores, k, 1.0);

  /* 5. dK = dScores^T @ Q */
  int64_t dst_shape[3];
  if (q->ndim == 2) { dst_shape[0] = (int64_t)Tk; dst_shape[1] = (int64_t)Tq; }
  else { dst_shape[0] = (int64_t)batch; dst_shape[1] = (int64_t)Tk; dst_shape[2] = (int64_t)Tq; }
  HeyTensor *dst = hey_tensor_alloc_new(q->ndim, dst_shape, dscores->dtype, dev, 0);
  for (size_t b = 0; b < batch; b++) {
    for (size_t r = 0; r < Tq; r++) {
      for (size_t c = 0; c < Tk; c++) {
        size_t s = b * Tq * Tk + r * Tk + c;
        size_t d = b * Tk * Tq + c * Tq + r;
        if (dscores->dtype == HEY_TENSOR_F32) ((float *)dst->storage->data)[d] = ((const float *)dscores->storage->data)[s];
        else ((double *)dst->storage->data)[d] = ((const double *)dscores->storage->data)[s];
      }
    }
  }
  hey_tensor_release(dscores);
  HeyTensor *dk = hey_tensor_matmul_core(dst, q, 1.0);
  hey_tensor_release(dst);

  if (!dq || !dk) {
    hey_tensor_release(dv);
    hey_tensor_release(dq);
    hey_tensor_release(dk);
    return hey_llvm_box_value(hey_nil());
  }

  HeyJsonObject *res = hey_json_object_new();
  hey_json_object_set_take(res, "dq", hey_tensor_value_take(dq));
  hey_json_object_set_take(res, "dk", hey_tensor_value_take(dk));
  hey_json_object_set_take(res, "dv", hey_tensor_value_take(dv));
  return hey_llvm_box_value(hey_json_value_take(res));
}

double hey_llvm_tensor_mse_loss_f64(HeyValue *pred_v, HeyValue *target_v) {
  HeyTensor *p = hey_tensor_require(pred_v, "mse_loss");
  HeyTensor *t = hey_tensor_require(target_v, "mse_loss");
  if (!p || !t || p->numel == 0) return 0.0;
  if (!hey_tensor_same_shape(p, t)) {
    hey_runtime_error("tensor.mse_loss: shape mismatch");
    return 0.0;
  }
  double sum = 0.0;
  for (size_t i = 0; i < p->numel; i++) {
    double d = hey_tensor_read_elem_f64(p, hey_tensor_logical_to_storage_index(p, i)) -
               hey_tensor_read_elem_f64(t, hey_tensor_logical_to_storage_index(t, i));
    sum += d * d;
  }
  double loss = sum / (double)p->numel;
  if (!isfinite(loss)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor.mse_loss produced infinity or NaN");
    return 0.0;
  }
  return loss;
}

HeyValue *hey_llvm_tensor_mse_backward_value(HeyValue *pred_v, HeyValue *target_v) {
  HeyTensor *p = hey_tensor_require(pred_v, "mse_backward");
  HeyTensor *t = hey_tensor_require(target_v, "mse_backward");
  if (!p || !t) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(p, t)) {
    hey_runtime_error("tensor.mse_backward: shape mismatch");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(p->ndim, p->shape, p->dtype, p->device_pref, 0);
  if (!out || p->numel == 0) return hey_llvm_box_value(hey_tensor_value_take(out));
  double scale = 2.0 / (double)p->numel;
  for (size_t i = 0; i < p->numel; i++) {
    double d = (hey_tensor_read_elem_f64(p, hey_tensor_logical_to_storage_index(p, i)) -
                hey_tensor_read_elem_f64(t, hey_tensor_logical_to_storage_index(t, i))) * scale;
    if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[i] = (float)d;
    else ((double *)out->storage->data)[i] = d;
  }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

HeyValue *hey_llvm_tensor_sgd_step_value(HeyValue *param_v, HeyValue *grad_v, double lr) {
  HeyTensor *p = hey_tensor_require(param_v, "sgd_step");
  HeyTensor *g = hey_tensor_require(grad_v, "sgd_step");
  if (!p || !g) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(p, g) || p->dtype != g->dtype) {
    hey_runtime_error("tensor.sgd_step: shape/dtype mismatch");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(p->ndim, p->shape, p->dtype, p->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  for (size_t i = 0; i < p->numel; i++) {
    double pv = hey_tensor_read_elem_f64(p, hey_tensor_logical_to_storage_index(p, i));
    double gv = hey_tensor_read_elem_f64(g, hey_tensor_logical_to_storage_index(g, i));
    double nv = pv - lr * gv;
    if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[i] = (float)nv;
    else if (out->dtype == HEY_TENSOR_F64) ((double *)out->storage->data)[i] = nv;
    else ((int64_t *)out->storage->data)[i] = (int64_t)nv;
  }
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

HeyValue *hey_llvm_tensor_sum_axis_value(HeyValue *a_v, int64_t axis) {
  HeyTensor *a = hey_tensor_require(a_v, "sum_axis");
  if (!a) return hey_llvm_box_value(hey_nil());
  if (a->ndim == 0) {
    hey_tensor_retain(a);
    return hey_llvm_box_value(hey_tensor_value_take(a));
  }
  if (axis < 0) axis += (int64_t)a->ndim;
  if (axis < 0 || axis >= (int64_t)a->ndim) {
    hey_runtime_error("tensor.sum_axis: axis out of range");
    return hey_llvm_box_value(hey_nil());
  }
  int64_t out_shape[HEY_TENSOR_MAX_DIMS];
  uint8_t out_ndim = 0;
  for (uint8_t d = 0; d < a->ndim; d++) {
    if ((int64_t)d != axis) out_shape[out_ndim++] = a->shape[d];
  }
  HeyTensor *out = hey_tensor_alloc_new(out_ndim, out_shape, a->dtype, a->device_pref, 1);
  if (!out) return hey_llvm_box_value(hey_nil());
  size_t outer = 1u, inner = 1u, ax_len = (size_t)a->shape[axis];
  for (int64_t d = 0; d < axis; d++) outer *= (size_t)a->shape[d];
  for (uint8_t d = (uint8_t)(axis + 1); d < a->ndim; d++) inner *= (size_t)a->shape[d];
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const HeyTensor *ua = ac ? ac : a;
  for (size_t o = 0; o < outer; o++) {
    for (size_t k = 0; k < ax_len; k++) {
      for (size_t in = 0; in < inner; in++) {
        size_t sidx = ua->offset + (o * ax_len + k) * inner + in;
        size_t didx = o * inner + in;
        if (out->dtype == HEY_TENSOR_F32) ((float *)out->storage->data)[didx] += ((const float *)ua->storage->data)[sidx];
        else if (out->dtype == HEY_TENSOR_F64) ((double *)out->storage->data)[didx] += ((const double *)ua->storage->data)[sidx];
        else ((int64_t *)out->storage->data)[didx] += ((const int64_t *)ua->storage->data)[sidx];
      }
    }
  }
  hey_tensor_release(ac);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

/* ----------------------------------------------------------------------------
 * Fast 2D Matrix-Rows <-> Tensor Bridge (re-backs stdlib:Matrix on Tensor/AMX
 * while preserving 100% Int vs Float array fidelity for all existing specs!)
 * ---------------------------------------------------------------------------- */

static int hey_rows_are_all_i64(HeyJsonArray *rows) {
  if (!rows || rows->count == 0) return 1;
  HeyArrayRepr outer_repr = hey_json_array_repr(rows);
  if (outer_repr != HEY_ARRAY_REPR_BOXED) return 0;
  for (size_t r = 0; r < rows->count; r++) {
    HeyValue rv = rows->storage.items[r];
    if (rv.kind != HEY_ARRAY || !rv.as.array_value) return 0;
    HeyJsonArray *row = rv.as.array_value;
    HeyArrayRepr rr = hey_json_array_repr(row);
    if (rr == HEY_ARRAY_REPR_I64 || rr == HEY_ARRAY_REPR_EMPTY) continue;
    if (rr == HEY_ARRAY_REPR_F64) return 0;
    if (rr == HEY_ARRAY_REPR_BOXED) {
      for (size_t c = 0; c < row->count; c++) {
        if (row->storage.items[c].kind != HEY_INT) return 0;
      }
    } else {
      return 0;
    }
  }
  return 1;
}

static HeyTensor *hey_rows_to_tensor_2d(HeyJsonArray *rows, uint8_t dtype) {
  size_t R = rows ? rows->count : 0u;
  size_t C = 0u;
  if (R > 0 && hey_json_array_repr(rows) == HEY_ARRAY_REPR_BOXED) {
    HeyValue r0 = rows->storage.items[0];
    if (r0.kind == HEY_ARRAY && r0.as.array_value) C = r0.as.array_value->count;
  }
  int64_t shape[2] = {(int64_t)R, (int64_t)C};
  HeyTensor *t = hey_tensor_alloc_new(2, shape, dtype, HEY_TENSOR_DEV_AUTO, 0);
  if (!t || R == 0 || C == 0) return t;
  for (size_t r = 0; r < R; r++) {
    HeyValue rv = rows->storage.items[r];
    if (rv.kind != HEY_ARRAY || !rv.as.array_value || rv.as.array_value->count != C) {
      hey_tensor_release(t);
      hey_runtime_error("Matrix: non-rectangular rows");
      return NULL;
    }
    HeyJsonArray *row = rv.as.array_value;
    HeyArrayRepr rr = hey_json_array_repr(row);
    if (dtype == HEY_TENSOR_F64) {
      double *dst = (double *)t->storage->data + r * C;
      if (rr == HEY_ARRAY_REPR_F64) {
        memcpy(dst, row->storage.f64_items, C * sizeof(double));
      } else if (rr == HEY_ARRAY_REPR_I64) {
        for (size_t c = 0; c < C; c++) dst[c] = (double)row->storage.i64_items[c];
      } else if (rr == HEY_ARRAY_REPR_BOXED) {
        for (size_t c = 0; c < C; c++) {
          double v = 0.0;
          if (!hey_tensor_extract_number_f64(&row->storage.items[c], &v)) {
            hey_tensor_release(t);
            hey_runtime_error("Matrix: expected numeric elements");
            return NULL;
          }
          dst[c] = v;
        }
      }
    } else {
      int64_t *dst = (int64_t *)t->storage->data + r * C;
      if (rr == HEY_ARRAY_REPR_I64) {
        memcpy(dst, row->storage.i64_items, C * sizeof(int64_t));
      } else if (rr == HEY_ARRAY_REPR_BOXED) {
        for (size_t c = 0; c < C; c++) dst[c] = (int64_t)row->storage.items[c].as.int_value;
      }
    }
  }
  return t;
}

/* Fast conversion of 2D contiguous Tensor -> Array[Array] using bulk unboxed row allocation! */
static HeyValue hey_tensor_2d_to_rows_fast(const HeyTensor *t) {
  size_t R = (t->ndim >= 1) ? (size_t)t->shape[0] : 0u;
  size_t C = (t->ndim >= 2) ? (size_t)t->shape[1] : 0u;
  HeyJsonArray *outer = hey_json_array_new();
  if (R == 0) return hey_json_array_value_take(outer);
  HeyTensor *tc = t->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(t, t->dtype, t->device_pref);
  const HeyTensor *u = tc ? tc : t;
  for (size_t r = 0; r < R; r++) {
    HeyJsonArray *row = hey_json_array_new();
    if (C > 0) {
      if (u->dtype == HEY_TENSOR_F64) {
        const double *src = (const double *)u->storage->data + u->offset + r * C;
        hey_json_array_resize_storage(row, C, HEY_ARRAY_REPR_F64);
        memcpy(row->storage.f64_items, src, C * sizeof(double));
        row->count = C;
      } else if (u->dtype == HEY_TENSOR_I64) {
        const int64_t *src = (const int64_t *)u->storage->data + u->offset + r * C;
        hey_json_array_resize_storage(row, C, HEY_ARRAY_REPR_I64);
        memcpy(row->storage.i64_items, src, C * sizeof(int64_t));
        row->count = C;
      } else {
        const float *src = (const float *)u->storage->data + u->offset + r * C;
        hey_json_array_resize_storage(row, C, HEY_ARRAY_REPR_F64);
        for (size_t c = 0; c < C; c++) row->storage.f64_items[c] = (double)src[c];
        row->count = C;
      }
    }
    hey_json_array_append_take(outer, hey_json_array_value_take(row));
  }
  hey_tensor_release(tc);
  return hey_json_array_value_take(outer);
}

HeyValue *hey_llvm_tensor_matrix_multiply_rows_value(HeyValue *left_v, HeyValue *right_v) {
  hey_tensor_ensure_ops();
  if (!left_v || ((uintptr_t)left_v & 1u) != 0u || left_v->kind != HEY_ARRAY || !left_v->as.array_value ||
      !right_v || ((uintptr_t)right_v & 1u) != 0u || right_v->kind != HEY_ARRAY || !right_v->as.array_value) {
    hey_runtime_error("Matrix.multiply expects valid matrix rows");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonArray *lr = left_v->as.array_value;
  HeyJsonArray *rr = right_v->as.array_value;
  if (lr->count == 0 || rr->count == 0) {
    return hey_llvm_box_value(hey_json_array_value_take(hey_json_array_new()));
  }
  uint8_t dtype = (hey_rows_are_all_i64(lr) && hey_rows_are_all_i64(rr)) ? HEY_TENSOR_I64 : HEY_TENSOR_F64;
  double t_conv_in0 = hey_tensor_now_us();
  HeyTensor *a = hey_rows_to_tensor_2d(lr, dtype);
  HeyTensor *b = a ? hey_rows_to_tensor_2d(rr, dtype) : NULL;
  double conv_in_us = hey_tensor_now_us() - t_conv_in0;
  HeyTensor *c = (a && b) ? hey_tensor_matmul_core(a, b, 1.0) : NULL;
  double t_conv_out0 = hey_tensor_now_us();
  HeyValue out = c ? hey_tensor_2d_to_rows_fast(c) : hey_nil();
  double conv_out_us = hey_tensor_now_us() - t_conv_out0;
  hey_tensor_last_convert_us += conv_in_us + conv_out_us;
  hey_tensor_release(c);
  hey_tensor_release(b);
  hey_tensor_release(a);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_tensor_matrix_binop_rows_value(HeyValue *left_v, HeyValue *right_v, int64_t op_code) {
  hey_tensor_ensure_ops();
  if (!left_v || ((uintptr_t)left_v & 1u) != 0u || left_v->kind != HEY_ARRAY || !left_v->as.array_value ||
      !right_v || ((uintptr_t)right_v & 1u) != 0u || right_v->kind != HEY_ARRAY || !right_v->as.array_value) {
    hey_runtime_error("Matrix elementwise op expects valid matrix rows");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonArray *lr = left_v->as.array_value;
  HeyJsonArray *rr = right_v->as.array_value;
  if (lr->count == 0) return hey_llvm_box_value(hey_json_array_value_take(hey_json_array_new()));
  uint8_t dtype = (hey_rows_are_all_i64(lr) && hey_rows_are_all_i64(rr)) ? HEY_TENSOR_I64 : HEY_TENSOR_F64;
  HeyTensor *a = hey_rows_to_tensor_2d(lr, dtype);
  HeyTensor *b = a ? hey_rows_to_tensor_2d(rr, dtype) : NULL;
  HeyTensor *c = (a && b) ? hey_tensor_binop_core(a, b, (int)op_code) : NULL;
  HeyValue out = c ? hey_tensor_2d_to_rows_fast(c) : hey_nil();
  hey_tensor_release(c);
  hey_tensor_release(b);
  hey_tensor_release(a);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_tensor_matrix_scale_rows_value(HeyValue *rows_v, HeyValue *scalar_v) {
  hey_tensor_ensure_ops();
  if (!rows_v || ((uintptr_t)rows_v & 1u) != 0u || rows_v->kind != HEY_ARRAY || !rows_v->as.array_value) {
    hey_runtime_error("Matrix.scale expects valid matrix rows");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonArray *rows = rows_v->as.array_value;
  if (rows->count == 0) return hey_llvm_box_value(hey_json_array_value_take(hey_json_array_new()));
  int scalar_is_int = (((uintptr_t)scalar_v & 1u) != 0u) || (scalar_v && scalar_v->kind == HEY_INT);
  double sc = 0.0;
  if (!hey_tensor_extract_number_f64(scalar_v, &sc)) {
    hey_runtime_error("Matrix.scale expects a numeric scalar");
    return hey_llvm_box_value(hey_nil());
  }
  uint8_t dtype = (scalar_is_int && hey_rows_are_all_i64(rows)) ? HEY_TENSOR_I64 : HEY_TENSOR_F64;
  HeyTensor *a = hey_rows_to_tensor_2d(rows, dtype);
  HeyTensor *c = a ? hey_tensor_scale_core(a, sc) : NULL;
  HeyValue out = c ? hey_tensor_2d_to_rows_fast(c) : hey_nil();
  hey_tensor_release(c);
  hey_tensor_release(a);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_tensor_matrix_transpose_rows_value(HeyValue *rows_v) {
  hey_tensor_ensure_ops();
  if (!rows_v || ((uintptr_t)rows_v & 1u) != 0u || rows_v->kind != HEY_ARRAY || !rows_v->as.array_value) {
    hey_runtime_error("Matrix.transpose expects valid matrix rows");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonArray *rows = rows_v->as.array_value;
  if (rows->count == 0) return hey_llvm_box_value(hey_json_array_value_take(hey_json_array_new()));
  uint8_t dtype = hey_rows_are_all_i64(rows) ? HEY_TENSOR_I64 : HEY_TENSOR_F64;
  HeyTensor *a = hey_rows_to_tensor_2d(rows, dtype);
  if (!a) return hey_llvm_box_value(hey_nil());
  size_t R = (size_t)a->shape[0], C = (size_t)a->shape[1];
  int64_t tshape[2] = {(int64_t)C, (int64_t)R};
  HeyTensor *at = hey_tensor_alloc_new(2, tshape, dtype, HEY_TENSOR_DEV_AUTO, 0);
  if (at && R > 0 && C > 0) {
    if (dtype == HEY_TENSOR_F64) {
#if defined(__APPLE__)
      if (hey_tb.vdsp_mtrans_d) {
        hey_tb.vdsp_mtrans_d((const double *)a->storage->data, 1, (double *)at->storage->data, 1, (unsigned long)C, (unsigned long)R);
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
  HeyValue out = at ? hey_tensor_2d_to_rows_fast(at) : hey_nil();
  hey_tensor_release(at);
  hey_tensor_release(a);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_tensor_matrix_dot_value(HeyValue *left_v, HeyValue *right_v) {
  hey_tensor_ensure_ops();
  if (!left_v || ((uintptr_t)left_v & 1u) != 0u || left_v->kind != HEY_ARRAY || !left_v->as.array_value ||
      !right_v || ((uintptr_t)right_v & 1u) != 0u || right_v->kind != HEY_ARRAY || !right_v->as.array_value) {
    hey_runtime_error("Matrix.dot expects two Arrays");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonArray *la = left_v->as.array_value;
  HeyJsonArray *ra = right_v->as.array_value;
  size_t n = la->count < ra->count ? la->count : ra->count;
  if (n == 0) return hey_llvm_box_value(hey_int(0));
  HeyArrayRepr lr = hey_json_array_repr(la);
  HeyArrayRepr rr = hey_json_array_repr(ra);
  if (lr == HEY_ARRAY_REPR_I64 && rr == HEY_ARRAY_REPR_I64) {
    int64_t acc = 0;
    for (size_t i = 0; i < n; i++) acc += la->storage.i64_items[i] * ra->storage.i64_items[i];
    return hey_llvm_box_value(hey_int((long)acc));
  }
  if (lr == HEY_ARRAY_REPR_F64 && rr == HEY_ARRAY_REPR_F64) {
    double acc = 0.0;
    for (size_t i = 0; i < n; i++) acc += la->storage.f64_items[i] * ra->storage.f64_items[i];
    if (!isfinite(acc)) { hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "Matrix.dot produced infinity or NaN"); return hey_llvm_box_value(hey_nil()); }
    return hey_llvm_box_value(hey_float(acc));
  }
  int all_int = 1;
  double dacc = 0.0;
  int64_t iacc = 0;
  for (size_t i = 0; i < n; i++) {
    HeyValue lv = hey_json_array_get_elem(la, i);
    HeyValue rv = hey_json_array_get_elem(ra, i);
    if (lv.kind == HEY_INT && rv.kind == HEY_INT && all_int) {
      iacc += (int64_t)lv.as.int_value * (int64_t)rv.as.int_value;
      dacc += (double)lv.as.int_value * (double)rv.as.int_value;
    } else {
      all_int = 0;
      double ld = 0.0, rd = 0.0;
      if (!hey_tensor_extract_number_f64(&lv, &ld) || !hey_tensor_extract_number_f64(&rv, &rd)) {
        hey_runtime_error("Matrix.dot expects numeric arrays");
        return hey_llvm_box_value(hey_nil());
      }
      dacc += ld * rd;
    }
  }
  if (all_int) return hey_llvm_box_value(hey_int((long)iacc));
  if (!isfinite(dacc)) { hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "Matrix.dot produced infinity or NaN"); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_float(dacc));
}

