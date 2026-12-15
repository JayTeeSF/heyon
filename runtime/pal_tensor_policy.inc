// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Unified Deterministic Capability-Calibrated Tensor Device Policy
 *
 * Single source of truth for CPU-vs-GPU placement across ALL tensor ops:
 *   matmul, graph_eval (Metal + CUDA), argmax_rows, top_k_rows,
 *   flash_attention, rms_norm, layer_norm_residual, silu, swiglu,
 *   adamw_step, dequantize, matmul_quantized, softmax, layer_norm,
 *   and elementwise ops.
 *
 * Properties:
 *   - Hardware profile calibrated once at backend init (Accelerate AMX /
 *     OpenBLAS / scalar CPU vs Metal / CUDA).
 *   - HEY_TENSOR_DEVICE environment override cached once at backend init
 *     (zero getenv() calls on hot op paths) and applied uniformly.
 *   - 100% deterministic: zero mutable call counters or cold/warm flips.
 *   - Explicit Device.gpu() fails loudly on unsupported dtype/params/backend
 *     (never silently falls back to CPU or downcasts f64 -> f32).
 * ============================================================================ */

typedef enum {
  HEY_TOP_MATMUL       = 0,
  HEY_TOP_GRAPH        = 1,
  HEY_TOP_ARGMAX_ROWS  = 2,
  HEY_TOP_TOP_K_ROWS   = 3,
  HEY_TOP_FLASH_ATTN   = 4,
  HEY_TOP_MATMUL_QUANT = 5,
  HEY_TOP_ELEMENTWISE  = 6
} HeyTensorOpKind;

typedef struct HeyTensorOpWork {
  HeyTensorOpKind kind;
  const char *op_name;
  uint8_t dtype;
  int gpu_dtype_ok;
  int gpu_param_ok;
  const char *gpu_unsupported_reason;
  const char *gpu_param_error;
  double flops;
  double io_bytes;
  double elem_ops;
  double elem_bytes;
  double non_resident_bytes;
  double peak_buf_bytes;
  size_t numel;
  size_t rows;
  size_t compute_ops;
  int is_skinny;
  int all_resident;
  int has_f16;
} HeyTensorOpWork;

typedef struct HeyTensorPolicyDecision {
  uint8_t effective_dev;
  int env_forced;
  int want_gpu;
  int ok;
  const char *reason;
  char error_msg[256];
} HeyTensorPolicyDecision;

static void hey_tensor_hw_profile_init_cpu(HeyTensorHwProfile *prof) {
  prof->has_accelerate = hey_tb.accelerate_available ? 1 : 0;
  prof->has_openblas = hey_tb.openblas_available ? 1 : 0;

  if (prof->has_accelerate) {
    prof->cpu_dispatch_us = 15.0;
    prof->cpu_flops_per_us_f32 = 3.8e6;
    prof->cpu_flops_per_us_f64 = 1.9e6;
    prof->cpu_bytes_per_us = 1.5e5;
    prof->cpu_elem_bytes_per_us = 3.0e4;
    prof->cpu_f16_conv_bytes_per_us = 1.5e3;
  } else if (prof->has_openblas) {
    prof->cpu_dispatch_us = 25.0;
    prof->cpu_flops_per_us_f32 = 3.5e5;
    prof->cpu_flops_per_us_f64 = 1.8e5;
    prof->cpu_bytes_per_us = 4.0e4;
    prof->cpu_elem_bytes_per_us = 2.5e4;
    prof->cpu_f16_conv_bytes_per_us = 1.5e3;
  } else {
    prof->cpu_dispatch_us = 25.0;
    prof->cpu_flops_per_us_f32 = 3.0e4;
    prof->cpu_flops_per_us_f64 = 3.0e4;
    prof->cpu_bytes_per_us = 2.0e4;
    prof->cpu_elem_bytes_per_us = 2.0e4;
    prof->cpu_f16_conv_bytes_per_us = 1.5e3;
  }
}

static void hey_tensor_hw_profile_init_gpu(HeyTensorHwProfile *prof) {
  prof->is_metal = hey_tb.metal_available ? 1 : 0;
  prof->is_cuda = hey_tb.cuda_available ? 1 : 0;
  prof->has_gpu = (prof->is_metal || prof->is_cuda) ? 1 : 0;

  if (prof->is_metal) {
    prof->gpu_dispatch_us = 380.0;
    prof->gpu_graph_dispatch_us = 450.0;
    prof->gpu_graph_op_us = 25.0;
    prof->gpu_flops_per_us_f32 = 1.4e7;
    prof->gpu_flops_per_us_f16 = 2.8e7;
    prof->gpu_flops_per_us_bf16 = 1.2e7;
    prof->gpu_flops_per_us_f64 = 0.0;
    prof->gpu_bytes_per_us = 2.5e5;
    prof->gpu_stage_bytes_per_us = 3.0e4;
#if defined(__APPLE__)
    prof->max_gpu_buf_bytes = (double)hey_tb.mtl_max_buffer_length;
#else
    prof->max_gpu_buf_bytes = 0.0;
#endif
    prof->gpu_mem_limit_bytes = (double)hey_tb.gpu_memory_bytes * 0.75;
  } else if (prof->is_cuda) {
    prof->gpu_dispatch_us = 350.0;
    prof->gpu_graph_dispatch_us = 420.0;
    prof->gpu_graph_op_us = 20.0;
    prof->gpu_flops_per_us_f32 = 1.0e7;
    prof->gpu_flops_per_us_f16 = 2.0e7;
    prof->gpu_flops_per_us_bf16 = 1.0e7;
    prof->gpu_flops_per_us_f64 = 1.5e6;
    prof->gpu_bytes_per_us = 2.0e5;
    prof->gpu_stage_bytes_per_us = 1.2e4;
    prof->max_gpu_buf_bytes = 0.0;
    prof->gpu_mem_limit_bytes = 0.0;
  }

  /* Cache HEY_TENSOR_DEVICE once at backend init. */
  prof->env_override_valid = 1;
  prof->env_override_active = 0;
  prof->env_override_dev = HEY_TENSOR_DEV_AUTO;
  prof->env_override_err[0] = '\0';
  const char *env = getenv("HEY_TENSOR_DEVICE");
  if (!env || !env[0] || strcmp(env, "auto") == 0) return;
  if (strcmp(env, "cpu") == 0) {
    prof->env_override_active = 1;
    prof->env_override_dev = HEY_TENSOR_DEV_CPU;
  } else if (strcmp(env, "scalar") == 0) {
    prof->env_override_active = 1;
    prof->env_override_dev = HEY_TENSOR_DEV_SCALAR;
  } else if (strcmp(env, "gpu") == 0 || strcmp(env, "metal") == 0 || strcmp(env, "cuda") == 0) {
    if (strcmp(env, "metal") == 0 && !prof->is_metal) {
      prof->env_override_valid = 0;
      snprintf(prof->env_override_err, sizeof(prof->env_override_err), "%s",
               "tensor: HEY_TENSOR_DEVICE=metal requested but Metal GPU backend is unavailable on this host");
    } else if (strcmp(env, "cuda") == 0 && !prof->is_cuda) {
      prof->env_override_valid = 0;
      snprintf(prof->env_override_err, sizeof(prof->env_override_err), "%s",
               "tensor: HEY_TENSOR_DEVICE=cuda requested but CUDA GPU backend is unavailable on this host");
    } else if (!prof->has_gpu) {
      prof->env_override_valid = 0;
      snprintf(prof->env_override_err, sizeof(prof->env_override_err), "%s",
               "tensor: HEY_TENSOR_DEVICE=gpu requested but no GPU backend (Metal/CUDA) is available on this host");
    } else {
      prof->env_override_active = 1;
      prof->env_override_dev = HEY_TENSOR_DEV_GPU;
    }
  } else {
    prof->env_override_valid = 0;
    snprintf(prof->env_override_err, sizeof(prof->env_override_err), "%s",
             "tensor: invalid HEY_TENSOR_DEVICE (expected 'auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
  }
}

static inline void hey_tensor_record_dispatch(uint8_t dtype, uint8_t dev_req, const char *backend,
                                              const char *policy_reason, const char *fallback_reason) {
  hey_tensor_last_dtype = hey_tensor_dtype_name(dtype);
  hey_tensor_last_device_req = hey_tensor_device_name(dev_req);
  hey_tensor_last_backend = backend ? backend : "none";
  hey_tensor_last_policy_reason = policy_reason ? policy_reason : "";
  hey_tensor_last_fallback_reason = fallback_reason ? fallback_reason : "";
}

static HeyTensorPolicyDecision hey_tensor_policy_choose(const HeyTensorHwProfile *prof,
                                                        const HeyTensorOpWork *w,
                                                        uint8_t req_dev) {
  HeyTensorPolicyDecision d;
  memset(&d, 0, sizeof(d));
  d.effective_dev = req_dev;
  d.ok = 1;
  d.reason = "";

  if (d.effective_dev == HEY_TENSOR_DEV_AUTO) {
    if (!prof->env_override_valid) {
      d.ok = 0;
      snprintf(d.error_msg, sizeof(d.error_msg), "%s", prof->env_override_err);
      return d;
    }
    if (prof->env_override_active) {
      d.effective_dev = prof->env_override_dev;
      d.env_forced = 1;
    }
  }

  if (d.effective_dev == HEY_TENSOR_DEV_CPU) {
    d.want_gpu = 0;
    d.reason = d.env_forced ? "env_forced_cpu" : "forced_cpu";
    return d;
  }
  if (d.effective_dev == HEY_TENSOR_DEV_SCALAR) {
    d.want_gpu = 0;
    d.reason = d.env_forced ? "env_forced_scalar" : "forced_scalar";
    return d;
  }
  if (d.effective_dev == HEY_TENSOR_DEV_GPU) {
    const char *op = w->op_name ? w->op_name : "tensor";
    if (!prof->has_gpu) {
      d.ok = 0;
      snprintf(d.error_msg, sizeof(d.error_msg),
               "%s: explicit Device.gpu() requested but no GPU backend is available on this host", op);
      return d;
    }
    if (!w->gpu_dtype_ok) {
      d.ok = 0;
      snprintf(d.error_msg, sizeof(d.error_msg),
               "%s: explicit Device.gpu() does not support dtype '%s' on %s backend",
               op, hey_tensor_dtype_name(w->dtype), prof->is_metal ? "Metal" : "CUDA");
      return d;
    }
    if (!w->gpu_param_ok) {
      d.ok = 0;
      snprintf(d.error_msg, sizeof(d.error_msg), "%s: %s",
               op, w->gpu_param_error ? w->gpu_param_error : "explicit Device.gpu() does not support requested parameters");
      return d;
    }
    d.want_gpu = 1;
    d.reason = d.env_forced ? "env_forced_gpu" : "forced_gpu";
    return d;
  }

  /* Device.auto() — 100% deterministic, capability-calibrated roofline selection. */
  if (!prof->has_gpu) {
    d.want_gpu = 0;
    d.reason = "no_gpu_available";
    return d;
  }
  if (!w->gpu_dtype_ok) {
    d.want_gpu = 0;
    if (w->gpu_unsupported_reason && w->gpu_unsupported_reason[0]) {
      d.reason = w->gpu_unsupported_reason;
    } else if (w->dtype == HEY_TENSOR_F64 && prof->is_metal) {
      d.reason = "unsupported_dtype_f64_on_metal";
    } else {
      d.reason = "unsupported_dtype_on_gpu";
    }
    return d;
  }
  if (!w->gpu_param_ok) {
    d.want_gpu = 0;
    d.reason = (w->gpu_unsupported_reason && w->gpu_unsupported_reason[0])
      ? w->gpu_unsupported_reason
      : "auto_cpu_large_k";
    return d;
  }
  if (prof->max_gpu_buf_bytes > 0.0 && w->peak_buf_bytes > prof->max_gpu_buf_bytes) {
    d.want_gpu = 0;
    d.reason = "exceeds_gpu_buffer_limit";
    return d;
  }
  if (prof->gpu_mem_limit_bytes > 0.0 && w->io_bytes > prof->gpu_mem_limit_bytes) {
    d.want_gpu = 0;
    d.reason = "exceeds_gpu_buffer_limit";
    return d;
  }

  if (w->kind == HEY_TOP_MATMUL) {
    double intensity = (w->io_bytes > 0.0) ? (w->flops / w->io_bytes) : 0.0;
    if (w->dtype == HEY_TENSOR_F32 && (w->is_skinny || intensity < 16.0)) {
      d.want_gpu = 0;
      d.reason = "auto_cpu_low_intensity";
      return d;
    }
    double cpu_us = prof->cpu_dispatch_us;
    if (w->dtype == HEY_TENSOR_F16 || w->dtype == HEY_TENSOR_BF16) {
      cpu_us += (w->io_bytes / prof->cpu_f16_conv_bytes_per_us) + (w->flops / prof->cpu_flops_per_us_f32);
    } else if (w->dtype == HEY_TENSOR_F64) {
      cpu_us += (w->flops / prof->cpu_flops_per_us_f64) + (w->io_bytes / prof->cpu_bytes_per_us);
    } else {
      cpu_us += (w->flops / prof->cpu_flops_per_us_f32) + (w->io_bytes / prof->cpu_bytes_per_us);
    }

    double stage_us = w->non_resident_bytes / prof->gpu_stage_bytes_per_us;
    double gpu_compute_us = 0.0;
    if (w->dtype == HEY_TENSOR_F16) {
      gpu_compute_us = (w->flops / prof->gpu_flops_per_us_f16) + (w->io_bytes / prof->gpu_bytes_per_us);
    } else if (w->dtype == HEY_TENSOR_BF16) {
      gpu_compute_us = (prof->is_metal ? 150.0 : 0.0) + (w->flops / prof->gpu_flops_per_us_bf16) +
                       (w->io_bytes / (prof->is_metal ? 1.0e5 : prof->gpu_bytes_per_us));
    } else if (w->dtype == HEY_TENSOR_F64) {
      gpu_compute_us = (w->flops / prof->gpu_flops_per_us_f64) + (w->io_bytes / prof->gpu_bytes_per_us);
    } else {
      gpu_compute_us = (w->flops / prof->gpu_flops_per_us_f32) + (w->io_bytes / prof->gpu_bytes_per_us);
    }
    double warm_gpu_us = prof->gpu_dispatch_us + stage_us + gpu_compute_us;
    double resident_gpu_us = prof->gpu_dispatch_us + gpu_compute_us;
    double margin = prof->is_metal ? (w->all_resident ? 1.25 : 1.50) : 1.40;
    if (cpu_us <= warm_gpu_us * margin) {
      if (prof->is_metal) {
        d.reason = (!w->all_resident && cpu_us > resident_gpu_us * 1.25)
          ? "auto_cpu_host_transfer"
          : "auto_cpu_small_work";
      } else {
        d.reason = (stage_us > gpu_compute_us) ? "auto_cpu_host_transfer" : "auto_cpu_small_work";
      }
      d.want_gpu = 0;
      return d;
    }
    d.want_gpu = 1;
    if (prof->is_metal) {
      if (w->dtype == HEY_TENSOR_F16 || w->dtype == HEY_TENSOR_BF16) {
        d.reason = "auto_metal_f16_threshold";
      } else if (w->all_resident) {
        d.reason = "auto_metal_device_resident";
      } else {
        d.reason = "auto_metal_dense_threshold";
      }
    } else {
      d.reason = "auto_cuda_dense_threshold";
    }
    return d;
  }

  if (w->kind == HEY_TOP_GRAPH) {
    if (w->compute_ops == 0u) {
      d.want_gpu = 0;
      d.reason = "auto_cpu_graph_small_work";
      return d;
    }
    double cpu_graph_us = prof->cpu_dispatch_us;
    if (prof->has_accelerate) {
      if (w->has_f16) {
        cpu_graph_us += ((w->io_bytes + w->elem_bytes) / prof->cpu_f16_conv_bytes_per_us) +
                        (w->flops / prof->cpu_flops_per_us_f32);
      } else {
        cpu_graph_us += (w->flops / prof->cpu_flops_per_us_f32) +
                        (w->io_bytes / prof->cpu_bytes_per_us) +
                        (w->elem_bytes / prof->cpu_elem_bytes_per_us);
      }
    } else {
      cpu_graph_us += (w->flops / prof->cpu_flops_per_us_f32) +
                      ((w->io_bytes + w->elem_bytes) / prof->cpu_elem_bytes_per_us);
    }
    double gpu_f_rate = w->has_f16 ? prof->gpu_flops_per_us_f16 : prof->gpu_flops_per_us_f32;
    double gpu_graph_us = prof->gpu_graph_dispatch_us + ((double)w->compute_ops * prof->gpu_graph_op_us) +
                          (w->flops / gpu_f_rate) +
                          (w->elem_bytes / prof->gpu_bytes_per_us) +
                          (w->non_resident_bytes / prof->gpu_stage_bytes_per_us);
    double margin = (w->non_resident_bytes > 262144.0) ? 1.30 : 1.15;
    if (cpu_graph_us > gpu_graph_us * margin) {
      d.want_gpu = 1;
      if (prof->is_metal) {
        d.reason = (w->non_resident_bytes <= 262144.0) ? "auto_metal_graph_fused" : "auto_metal_graph_dense";
      } else {
        d.reason = "auto_cuda_graph_dense";
      }
    } else {
      d.want_gpu = 0;
      d.reason = (w->elem_ops < 65536.0 && w->flops < 5.0e7)
        ? "auto_cpu_graph_small_work"
        : "auto_cpu_small_work";
    }
    return d;
  }

  if (w->kind == HEY_TOP_ARGMAX_ROWS) {
    size_t thresh = (w->dtype == HEY_TENSOR_F16) ? 262144u : (w->all_resident ? 1048576u : 2097152u);
    if (w->rows >= 64u && w->numel >= thresh) {
      d.want_gpu = 1;
      d.reason = prof->is_metal
        ? (w->all_resident ? "auto_metal_device_resident" : "auto_metal_dense_threshold")
        : "auto_cuda_dense_threshold";
    } else {
      d.want_gpu = 0;
      d.reason = "auto_cpu_small_work";
    }
    return d;
  }

  if (w->kind == HEY_TOP_TOP_K_ROWS) {
    size_t thresh = (w->dtype == HEY_TENSOR_F16) ? 131072u : (w->all_resident ? 524288u : 1048576u);
    if (w->rows >= 64u && w->numel >= thresh) {
      d.want_gpu = 1;
      d.reason = prof->is_metal
        ? (w->all_resident ? "auto_metal_device_resident" : "auto_metal_dense_threshold")
        : "auto_cuda_dense_threshold";
    } else {
      d.want_gpu = 0;
      d.reason = "auto_cpu_small_work";
    }
    return d;
  }

  if (w->kind == HEY_TOP_FLASH_ATTN) {
    double cpu_us = prof->cpu_dispatch_us + (w->flops / (prof->cpu_flops_per_us_f32 * 0.20));
    double gpu_us = prof->gpu_dispatch_us + (w->flops / prof->gpu_flops_per_us_f32) +
                    (w->non_resident_bytes / prof->gpu_stage_bytes_per_us);
    if (w->flops >= 4.0e6 && cpu_us > gpu_us * 1.25) {
      d.want_gpu = 1;
      d.reason = prof->is_metal ? "auto_metal_dense_threshold" : "auto_cuda_dense_threshold";
    } else {
      d.want_gpu = 0;
      d.reason = "auto_cpu_small_work";
    }
    return d;
  }

  if (w->kind == HEY_TOP_MATMUL_QUANT) {
    double cpu_us = prof->cpu_dispatch_us + (w->flops / (prof->cpu_flops_per_us_f32 * 0.15));
    double gpu_us = prof->gpu_dispatch_us + (w->flops / prof->gpu_flops_per_us_f32) +
                    (w->non_resident_bytes / prof->gpu_stage_bytes_per_us);
    if (w->flops >= 2.0e6 && cpu_us > gpu_us * 1.25) {
      d.want_gpu = 1;
      d.reason = prof->is_metal ? "auto_metal_dense_threshold" : "auto_cuda_dense_threshold";
    } else {
      d.want_gpu = 0;
      d.reason = "auto_cpu_small_work";
    }
    return d;
  }

  /* HEY_TOP_ELEMENTWISE (norms, activations, adamw, dequant, softmax). */
  double cpu_elem_us = prof->cpu_dispatch_us + (w->io_bytes / prof->cpu_elem_bytes_per_us);
  double gpu_elem_us = prof->gpu_dispatch_us + (w->io_bytes / prof->gpu_bytes_per_us) +
                       (w->non_resident_bytes / prof->gpu_stage_bytes_per_us);
  if (w->numel >= 131072u && cpu_elem_us > gpu_elem_us * 1.15) {
    d.want_gpu = 1;
    d.reason = prof->is_metal
      ? (w->all_resident ? "auto_metal_device_resident" : "auto_metal_dense_threshold")
      : "auto_cuda_dense_threshold";
  } else {
    d.want_gpu = 0;
    d.reason = "auto_cpu_small_work";
  }
  return d;
}
