// SPDX-License-Identifier: Apache-2.0
/* ----------------------------------------------------------------------------
 * Core Tensor Matmul Dispatcher (2D & 3D batched, zero-copy transpose aware)
 * ---------------------------------------------------------------------------- */

static int jyt_tensor_is_2d_transposed_contiguous(const JytTensor *t) {
  return t->ndim == 2 && t->offset == 0 && t->strides[0] == 1 && t->strides[1] == t->shape[0];
}

static void jyt_gemm_f16_bf16_scalar(const uint16_t *A, int transA, int lda,
                                     const uint16_t *B, int transB, int ldb,
                                     uint16_t *C, int ldc, int M, int N, int K,
                                     double alpha, int is_bf16) {
  for (int i = 0; i < M; i++) {
    for (int j = 0; j < N; j++) {
      double acc = 0.0;
      for (int k = 0; k < K; k++) {
        uint16_t ah = transA ? A[k * lda + i] : A[i * lda + k];
        uint16_t bh = transB ? B[j * ldb + k] : B[k * ldb + j];
        float av = is_bf16 ? jyt_bf16_to_f32(ah) : jyt_f16_to_f32(ah);
        float bv = is_bf16 ? jyt_bf16_to_f32(bh) : jyt_f16_to_f32(bh);
        acc += (double)av * (double)bv;
      }
      float res = (float)(acc * alpha);
      C[i * ldc + j] = is_bf16 ? jyt_f32_to_bf16(res) : jyt_f32_to_f16(res);
    }
  }
}

static JytTensor *jyt_tensor_matmul_core_ex_dev(const JytTensor *a, const JytTensor *b, double alpha,
                                                size_t repeats, uint8_t force_dev_override) {
  if (repeats == 0) repeats = 1;
  if ((a->ndim != 2 && a->ndim != 3) || a->ndim != b->ndim) {
    jyt_runtime_error("tensor.matmul expects two 2D [M,K]@[K,N] or two 3D [B,M,K]@[B,K,N] tensors");
    return NULL;
  }
  if (a->dtype != b->dtype || jyt_tensor_is_quant_dtype(a->dtype)) {
    jyt_runtime_error("tensor.matmul expects matching non-quantized dtypes (use Tensor.matmul_quantized for quantized weights)");
    return NULL;
  }

  size_t batch = (a->ndim == 3) ? (size_t)a->shape[0] : 1u;
  if (a->ndim == 3 && a->shape[0] != b->shape[0]) {
    jyt_runtime_error("tensor.matmul batch dimension mismatch");
    return NULL;
  }
  size_t M = (size_t)a->shape[a->ndim - 2];
  size_t K = (size_t)a->shape[a->ndim - 1];
  size_t K2 = (size_t)b->shape[b->ndim - 2];
  size_t N = (size_t)b->shape[b->ndim - 1];
  if (K != K2) {
    jyt_runtime_error("tensor.matmul inner dimension mismatch");
    return NULL;
  }

  uint8_t req_dev = a->device_pref;
  if (b->device_pref == JYT_TENSOR_DEV_GPU) req_dev = JYT_TENSOR_DEV_GPU;
  else if (req_dev == JYT_TENSOR_DEV_AUTO && b->device_pref != JYT_TENSOR_DEV_AUTO) req_dev = b->device_pref;
  if (force_dev_override != JYT_TENSOR_DEV_AUTO) req_dev = force_dev_override;
  jyt_tensor_backends_ensure_for_dev(req_dev);

  jyt_tensor_last_dtype = jyt_tensor_dtype_name(a->dtype);
  jyt_tensor_last_device_req = jyt_tensor_device_name(req_dev);
  jyt_tensor_last_fallback_reason = "";
  jyt_tensor_last_policy_reason = "";
  jyt_tensor_last_setup_us = 0.0;
  jyt_tensor_last_convert_us = 0.0;
  jyt_tensor_last_sync_us = 0.0;

  int64_t out_shape[3];
  if (a->ndim == 3) {
    out_shape[0] = (int64_t)batch;
    out_shape[1] = (int64_t)M;
    out_shape[2] = (int64_t)N;
  } else {
    out_shape[0] = (int64_t)M;
    out_shape[1] = (int64_t)N;
  }

  if (batch == 0 || M == 0 || N == 0 || K == 0) {
    JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, out_shape, a->dtype, req_dev, JYT_TENSOR_DEV_CPU, 1);
    if (!out) return NULL;
    jyt_tensor_record_dispatch(a->dtype, req_dev, "empty", "empty_input", "empty_input");
    return out;
  }

  /* Detect zero-copy transposed 2D views so BLAS/MPS consume them without copying! */
  int transA = (a->ndim == 2 && !a->is_contiguous && jyt_tensor_is_2d_transposed_contiguous(a));
  int transB = (b->ndim == 2 && !b->is_contiguous && jyt_tensor_is_2d_transposed_contiguous(b));
  int a_resident_gpu = ((a->is_contiguous || transA) && a->offset == 0 && a->storage->is_metal_shared);
  int b_resident_gpu = ((b->is_contiguous || transB) && b->offset == 0 && b->storage->is_metal_shared);

  /* Unified deterministic capability-calibrated placement decision. */
  size_t es = jyt_tensor_dtype_size(a->dtype);
  double a_bytes = (double)batch * (double)M * (double)K * (double)es;
  double b_bytes = (double)batch * (double)K * (double)N * (double)es;
  double c_bytes = (double)batch * (double)M * (double)N * (double)es;
  double max_buf = a_bytes > b_bytes ? a_bytes : b_bytes;
  if (c_bytes > max_buf) max_buf = c_bytes;

  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_MATMUL;
  work.op_name = "tensor.matmul";
  work.dtype = a->dtype;
  work.gpu_dtype_ok = (a->dtype == JYT_TENSOR_F32 || a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16 ||
                       (jyt_hw_prof.is_cuda && a->dtype == JYT_TENSOR_F64));
  work.gpu_param_ok = 1;
  if (a->dtype == JYT_TENSOR_I64) {
    work.gpu_unsupported_reason = jyt_hw_prof.is_metal ? "unsupported_dtype_i64_on_metal" :
                                  (jyt_hw_prof.is_cuda ? "unsupported_dtype_i64_on_cuda" : "unsupported_dtype_i64");
  }
  work.flops = 2.0 * (double)batch * (double)M * (double)N * (double)K * (double)repeats;
  work.io_bytes = a_bytes + b_bytes + c_bytes;
  work.non_resident_bytes = (a_resident_gpu ? 0.0 : a_bytes) + (b_resident_gpu ? 0.0 : b_bytes);
  work.peak_buf_bytes = max_buf;
  work.is_skinny = (M == 1u || N == 1u || K == 1u);
  work.all_resident = (a_resident_gpu && b_resident_gpu);

  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  int env_forced = pol.env_forced;
  int want_gpu = pol.want_gpu;
  const char *policy_reason = pol.reason;
  jyt_tensor_last_device_req = jyt_tensor_device_name(dev);

  uint8_t storage_dev = want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t logical_out_dev = env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  double t_alloc0 = jyt_tensor_now_us();
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, out_shape, a->dtype, logical_out_dev, storage_dev, 0);
  if (!out) return NULL;
  jyt_tensor_last_setup_us += (jyt_tensor_now_us() - t_alloc0);

  double t_contig0 = jyt_tensor_now_us();
  JytTensor *ac = (a->is_contiguous || transA) ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, storage_dev);
  JytTensor *bc = (b->is_contiguous || transB) ? NULL : jyt_tensor_make_contiguous_copy(b, b->dtype, storage_dev);
  if (ac || bc) jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t_contig0);
  const JytTensor *ua = ac ? ac : a;
  const JytTensor *ub = bc ? bc : b;
  int lda = transA ? (int)M : (int)K;
  int ldb = transB ? (int)K : (int)N;
  int ldc = (int)N;
  size_t flops = 2u * batch * M * N * K;

  int gpu_finite_status = 0;

  if (a->dtype == JYT_TENSOR_I64) {
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    const int64_t *pb = (const int64_t *)ub->storage->data + ub->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    for (size_t rep = 0; rep < repeats; rep++) {
      for (size_t bi = 0; bi < batch; bi++) {
        jyt_gemm_i64_cpu(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K);
      }
    }
    jyt_tensor_last_backend = "cpu_i64";
    jyt_tensor_last_fallback_reason = policy_reason;
    jyt_tensor_last_policy_reason = policy_reason;
    goto done;
  }

  if (dev == JYT_TENSOR_DEV_SCALAR) {
    for (size_t rep = 0; rep < repeats; rep++) {
      if (a->dtype == JYT_TENSOR_F32) {
        const float *pa = (const float *)ua->storage->data + ua->offset;
        const float *pb = (const float *)ub->storage->data + ub->offset;
        float *pc = (float *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_gemm_f32_scalar(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, (float)alpha);
        }
      } else if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
        const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
        const uint16_t *pb = (const uint16_t *)ub->storage->data + ub->offset;
        uint16_t *pc = (uint16_t *)out->storage->data;
        int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_gemm_f16_bf16_scalar(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, alpha, is_bf16);
        }
      } else {
        const double *pa = (const double *)ua->storage->data + ua->offset;
        const double *pb = (const double *)ub->storage->data + ub->offset;
        double *pc = (double *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_gemm_f64_scalar(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, alpha);
        }
      }
    }
    jyt_tensor_last_backend = "cpu_scalar";
    jyt_tensor_last_fallback_reason = policy_reason;
    jyt_tensor_last_policy_reason = policy_reason;
    goto done;
  }

  if (want_gpu) {
    int ran_gpu = 0;
#if defined(__APPLE__)
    if (jyt_tb.metal_available) {
      if (a->dtype == JYT_TENSOR_F32 || a->dtype == JYT_TENSOR_F16) {
        size_t es = jyt_tensor_dtype_size(a->dtype);
        const void *pa = (const char *)ua->storage->data + ua->offset * es;
        const void *pb = (const char *)ub->storage->data + ub->offset * es;
        void *pc = out->storage->data;
        void *mA = (ua->offset == 0 && ua->storage->is_metal_shared) ? ua->storage->mtl_buffer : NULL;
        void *mB = (ub->offset == 0 && ub->storage->is_metal_shared) ? ub->storage->mtl_buffer : NULL;
        void *mC = out->storage->is_metal_shared ? out->storage->mtl_buffer : NULL;
        ran_gpu = jyt_metal_mps_gemm_ex(a->dtype, batch, M, N, K, transA, transB, alpha,
                                        pa, mA, pb, mB, pc, mC, repeats, NULL, NULL, &gpu_finite_status);
        if (ran_gpu) {
          jyt_tensor_last_backend = (a->dtype == JYT_TENSOR_F16)
            ? (repeats > 1 ? "metal_mps_f16_pipelined" : "metal_mps_f16")
            : (repeats > 1 ? "metal_mps_pipelined" : "metal_mps");
          jyt_tensor_last_fallback_reason = "";
          jyt_tensor_last_policy_reason = policy_reason;
        }
      } else if (a->dtype == JYT_TENSOR_BF16) {
        ran_gpu = jyt_metal_bf16_gemm(batch, M, N, K, transA, transB, alpha, ua, ub, out, repeats);
        if (ran_gpu) {
          jyt_tensor_last_backend = repeats > 1 ? "metal_mps_bf16_pipelined" : "metal_mps_bf16";
          jyt_tensor_last_fallback_reason = "";
          jyt_tensor_last_policy_reason = policy_reason;
        }
      }
    }
#elif defined(__linux__)
    if (jyt_tb.cuda_available) {
      double t_st0 = jyt_tensor_now_us();
      JytTensor *ca = (transA || a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16)
        ? jyt_tensor_make_contiguous_copy(a, (a->dtype == JYT_TENSOR_F64 ? JYT_TENSOR_F64 : JYT_TENSOR_F32), dev) : NULL;
      JytTensor *cb = (transB || b->dtype == JYT_TENSOR_F16 || b->dtype == JYT_TENSOR_BF16)
        ? jyt_tensor_make_contiguous_copy(b, (b->dtype == JYT_TENSOR_F64 ? JYT_TENSOR_F64 : JYT_TENSOR_F32), dev) : NULL;
      if (ca || cb) jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t_st0);
      const JytTensor *ga = ca ? ca : ua;
      const JytTensor *gb = cb ? cb : ub;
      if (a->dtype == JYT_TENSOR_F64) {
        const double *pa = (const double *)ga->storage->data + ga->offset;
        const double *pb = (const double *)gb->storage->data + gb->offset;
        double *pc = (double *)out->storage->data;
        ran_gpu = 1;
        for (size_t rep = 0; rep < repeats && ran_gpu; rep++) {
          for (size_t bi = 0; bi < batch && ran_gpu; bi++) {
            ran_gpu = jyt_cuda_cublas_gemm_f64(M, N, K, alpha, pa + bi * M * K, pb + bi * K * N, pc + bi * M * N);
          }
        }
        if (ran_gpu) {
          jyt_tensor_last_backend = "cuda_cublas";
          jyt_tensor_last_fallback_reason = "";
          jyt_tensor_last_policy_reason = policy_reason;
        }
      } else {
        JytTensor *cf = (a->dtype == JYT_TENSOR_F32) ? NULL : jyt_tensor_alloc_new(a->ndim, out_shape, JYT_TENSOR_F32, dev, 0);
        const float *pa = (const float *)ga->storage->data + ga->offset;
        const float *pb = (const float *)gb->storage->data + gb->offset;
        float *pc = cf ? (float *)cf->storage->data : (float *)out->storage->data;
        ran_gpu = 1;
        for (size_t rep = 0; rep < repeats && ran_gpu; rep++) {
          for (size_t bi = 0; bi < batch && ran_gpu; bi++) {
            ran_gpu = jyt_cuda_cublas_gemm_f32(M, N, K, (float)alpha, pa + bi * M * K, pb + bi * K * N, pc + bi * M * N);
          }
        }
        if (ran_gpu && cf) {
          double t_dn0 = jyt_tensor_now_us();
          uint16_t *dst = (uint16_t *)out->storage->data;
          for (size_t i = 0; i < out->numel; i++) {
            dst[i] = (a->dtype == JYT_TENSOR_BF16) ? jyt_f32_to_bf16(pc[i]) : jyt_f32_to_f16(pc[i]);
          }
          jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t_dn0);
        }
        jyt_tensor_release(cf);
        if (ran_gpu) {
          jyt_tensor_last_backend = "cuda_cublas";
          jyt_tensor_last_fallback_reason = "";
          jyt_tensor_last_policy_reason = policy_reason;
        }
      }
      jyt_tensor_release(ca);
      jyt_tensor_release(cb);
    }
#endif
    if (ran_gpu) goto done;
    if (dev == JYT_TENSOR_DEV_GPU) {
      /* Guardrail #1: explicit Device.gpu() fails loudly instead of silently running on CPU. */
      jyt_tensor_release(ac);
      jyt_tensor_release(bc);
      jyt_tensor_release(out);
      jyt_runtime_error("tensor.matmul: GPU kernel execution failed on explicit Device.gpu()");
      return NULL;
    }
    policy_reason = "gpu_kernel_failed";
  }

  /* Record exact fallback & policy reason when executing on CPU / AMX / OpenBLAS. */
  jyt_tensor_last_fallback_reason = policy_reason;
  jyt_tensor_last_policy_reason = policy_reason;

  /* CPU / AMX / OpenBLAS fast path (f16/bf16 convert through f32 AMX sgemm). */
  if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
    double t_cv0 = jyt_tensor_now_us();
    JytTensor *af = jyt_tensor_make_contiguous_copy(a, JYT_TENSOR_F32, JYT_TENSOR_DEV_CPU);
    JytTensor *bf = jyt_tensor_make_contiguous_copy(b, JYT_TENSOR_F32, JYT_TENSOR_DEV_CPU);
    JytTensor *cf = (af && bf) ? jyt_tensor_alloc_new(a->ndim, out_shape, JYT_TENSOR_F32, JYT_TENSOR_DEV_CPU, 0) : NULL;
    jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t_cv0);
    if (af && bf && cf) {
      const float *pa = (const float *)af->storage->data;
      const float *pb = (const float *)bf->storage->data;
      float *pc = (float *)cf->storage->data;
      for (size_t rep = 0; rep < repeats; rep++) {
        for (size_t bi = 0; bi < batch; bi++) {
          if (jyt_tb.cblas_sgemm) {
            jyt_tb.cblas_sgemm(JYT_CBLAS_ROW_MAJOR, JYT_CBLAS_NO_TRANS, JYT_CBLAS_NO_TRANS,
                               (int)M, (int)N, (int)K, (float)alpha,
                               pa + bi * M * K, (int)K, pb + bi * K * N, (int)N,
                               0.0f, pc + bi * M * N, (int)N);
          } else {
            jyt_gemm_f32_blocked(pa + bi * M * K, 0, (int)K, pb + bi * K * N, 0, (int)N,
                                 pc + bi * M * N, (int)N, (int)M, (int)N, (int)K, (float)alpha);
          }
        }
      }
      uint16_t *dst = (uint16_t *)out->storage->data;
      for (size_t i = 0; i < out->numel; i++) {
        dst[i] = (a->dtype == JYT_TENSOR_BF16) ? jyt_f32_to_bf16(pc[i]) : jyt_f32_to_f16(pc[i]);
      }
      jyt_tensor_last_backend = jyt_tb.cblas_sgemm ? (jyt_tb.accelerate_available ? "accelerate_amx" : "openblas") : "cpu_c11";
    }
    jyt_tensor_release(cf);
    jyt_tensor_release(bf);
    jyt_tensor_release(af);
    goto done;
  }

  if (jyt_tb.cblas_sgemm && jyt_tb.cblas_dgemm) {
    int ctransA = transA ? JYT_CBLAS_TRANS : JYT_CBLAS_NO_TRANS;
    int ctransB = transB ? JYT_CBLAS_TRANS : JYT_CBLAS_NO_TRANS;
    for (size_t rep = 0; rep < repeats; rep++) {
      if (a->dtype == JYT_TENSOR_F32) {
        const float *pa = (const float *)ua->storage->data + ua->offset;
        const float *pb = (const float *)ub->storage->data + ub->offset;
        float *pc = (float *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_tb.cblas_sgemm(JYT_CBLAS_ROW_MAJOR, ctransA, ctransB, (int)M, (int)N, (int)K,
                             (float)alpha, pa + bi * M * K, lda, pb + bi * K * N, ldb,
                             0.0f, pc + bi * M * N, ldc);
        }
      } else {
        const double *pa = (const double *)ua->storage->data + ua->offset;
        const double *pb = (const double *)ub->storage->data + ub->offset;
        double *pc = (double *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_tb.cblas_dgemm(JYT_CBLAS_ROW_MAJOR, ctransA, ctransB, (int)M, (int)N, (int)K,
                             alpha, pa + bi * M * K, lda, pb + bi * K * N, ldb,
                             0.0, pc + bi * M * N, ldc);
        }
      }
    }
    jyt_tensor_last_backend = jyt_tb.accelerate_available ? "accelerate_amx" : "openblas";
  } else {
    for (size_t rep = 0; rep < repeats; rep++) {
      if (a->dtype == JYT_TENSOR_F32) {
        const float *pa = (const float *)ua->storage->data + ua->offset;
        const float *pb = (const float *)ub->storage->data + ub->offset;
        float *pc = (float *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_gemm_f32_blocked(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, (float)alpha);
        }
      } else {
        const double *pa = (const double *)ua->storage->data + ua->offset;
        const double *pb = (const double *)ub->storage->data + ub->offset;
        double *pc = (double *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          jyt_gemm_f64_blocked(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, alpha);
        }
      }
    }
    jyt_tensor_last_backend = "cpu_c11";
  }

done:
  jyt_tensor_release(ac);
  jyt_tensor_release(bc);
  jyt_tensor_cooperative_yield(flops);
  if (gpu_finite_status == -1) {
    jyt_tensor_release(out);
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC,
                     (a->dtype == JYT_TENSOR_F16)
                       ? "tensor: float16 operation produced infinity or NaN"
                       : "tensor: float32 operation produced infinity or NaN");
    return NULL;
  }
  if (gpu_finite_status == 0 && !jyt_tensor_check_finite_buffer(out)) {
    jyt_tensor_release(out);
    return NULL;
  }
  return out;
}

static JytTensor *jyt_tensor_matmul_core_ex(const JytTensor *a, const JytTensor *b, double alpha, size_t repeats) {
  return jyt_tensor_matmul_core_ex_dev(a, b, alpha, repeats, JYT_TENSOR_DEV_AUTO);
}

static JytTensor *jyt_tensor_matmul_core(const JytTensor *a, const JytTensor *b, double alpha) {
  return jyt_tensor_matmul_core_ex_dev(a, b, alpha, 1u, JYT_TENSOR_DEV_AUTO);
}

/* ----------------------------------------------------------------------------
 * Elementwise, Reduction, Activation, Softmax, LayerNorm & Attention Kernels
 * ---------------------------------------------------------------------------- */

static int jyt_tensor_same_shape(const JytTensor *a, const JytTensor *b) {
  if (a->ndim != b->ndim) return 0;
  for (uint8_t d = 0; d < a->ndim; d++) if (a->shape[d] != b->shape[d]) return 0;
  return 1;
}

/* op: 0=add, 1=sub, 2=mul */
static JytTensor *jyt_tensor_binop_core_dev(const JytTensor *a, const JytTensor *b, int op, uint8_t storage_dev_override) {
  if (a->dtype != b->dtype) {
    jyt_runtime_error("tensor elementwise op expects matching dtypes");
    return NULL;
  }
  int bias_bcast = (a->ndim >= 2 && b->ndim == 1 && a->shape[a->ndim - 1] == b->shape[0]);
  if (!jyt_tensor_same_shape(a, b) && !bias_bcast) {
    jyt_runtime_error("tensor elementwise op shape mismatch");
    return NULL;
  }
  uint8_t dev = (b->device_pref == JYT_TENSOR_DEV_GPU) ? JYT_TENSOR_DEV_GPU : a->device_pref;
  jyt_tensor_backends_ensure_for_dev(dev);
  uint8_t st_dev = (storage_dev_override != JYT_TENSOR_DEV_AUTO) ? storage_dev_override : JYT_TENSOR_DEV_CPU;
  if (storage_dev_override == JYT_TENSOR_DEV_AUTO && dev == JYT_TENSOR_DEV_GPU) st_dev = JYT_TENSOR_DEV_GPU;
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, dev, st_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;

  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, st_dev);
  JytTensor *bc = b->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(b, b->dtype, st_dev);
  const JytTensor *ua = ac ? ac : a;
  const JytTensor *ub = bc ? bc : b;
  size_t n = a->numel;
  size_t last_d = bias_bcast ? (size_t)b->shape[0] : n;

  if (a->dtype == JYT_TENSOR_I64) {
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    const int64_t *pb = (const int64_t *)ub->storage->data + ub->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    if (!bias_bcast) {
      if (op == 0) for (size_t i = 0; i < n; i++) pc[i] = pa[i] + pb[i];
      else if (op == 1) for (size_t i = 0; i < n; i++) pc[i] = pa[i] - pb[i];
      else for (size_t i = 0; i < n; i++) pc[i] = pa[i] * pb[i];
    } else {
      size_t rows = n / last_d;
      for (size_t r = 0; r < rows; r++) {
        const int64_t *ra = pa + r * last_d;
        int64_t *rc = pc + r * last_d;
        if (op == 0) for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] + pb[c];
        else if (op == 1) for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] - pb[c];
        else for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] * pb[c];
      }
    }
  } else if (a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    const float *pb = (const float *)ub->storage->data + ub->offset;
    float *pc = (float *)out->storage->data;
#if defined(__APPLE__)
    if (!bias_bcast && dev != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_vadd_f && jyt_tb.vdsp_vsub_f && jyt_tb.vdsp_vmul_f) {
      if (op == 0) jyt_tb.vdsp_vadd_f(pa, 1, pb, 1, pc, 1, (unsigned long)n);
      /* Note: vDSP_vsub computes C = B - A, so pass (pb, pa) for A - B! */
      else if (op == 1) jyt_tb.vdsp_vsub_f(pb, 1, pa, 1, pc, 1, (unsigned long)n);
      else jyt_tb.vdsp_vmul_f(pa, 1, pb, 1, pc, 1, (unsigned long)n);
    } else
#endif
    if (!bias_bcast) {
      if (op == 0) for (size_t i = 0; i < n; i++) pc[i] = pa[i] + pb[i];
      else if (op == 1) for (size_t i = 0; i < n; i++) pc[i] = pa[i] - pb[i];
      else for (size_t i = 0; i < n; i++) pc[i] = pa[i] * pb[i];
    } else {
      size_t rows = n / last_d;
      for (size_t r = 0; r < rows; r++) {
        const float *ra = pa + r * last_d;
        float *rc = pc + r * last_d;
        if (op == 0) for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] + pb[c];
        else if (op == 1) for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] - pb[c];
        else for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] * pb[c];
      }
    }
  } else if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    const uint16_t *pb = (const uint16_t *)ub->storage->data + ub->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
    for (size_t i = 0; i < n; i++) {
      float av = is_bf16 ? jyt_bf16_to_f32(pa[i]) : jyt_f16_to_f32(pa[i]);
      float bv = is_bf16 ? jyt_bf16_to_f32(pb[bias_bcast ? (i % last_d) : i]) : jyt_f16_to_f32(pb[bias_bcast ? (i % last_d) : i]);
      float r = (op == 0) ? (av + bv) : ((op == 1) ? (av - bv) : (av * bv));
      pc[i] = is_bf16 ? jyt_f32_to_bf16(r) : jyt_f32_to_f16(r);
    }
  } else {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    const double *pb = (const double *)ub->storage->data + ub->offset;
    double *pc = (double *)out->storage->data;
#if defined(__APPLE__)
    if (!bias_bcast && dev != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_vadd_d && jyt_tb.vdsp_vsub_d && jyt_tb.vdsp_vmul_d) {
      if (op == 0) jyt_tb.vdsp_vadd_d(pa, 1, pb, 1, pc, 1, (unsigned long)n);
      else if (op == 1) jyt_tb.vdsp_vsub_d(pb, 1, pa, 1, pc, 1, (unsigned long)n);
      else jyt_tb.vdsp_vmul_d(pa, 1, pb, 1, pc, 1, (unsigned long)n);
    } else
#endif
    if (!bias_bcast) {
      if (op == 0) for (size_t i = 0; i < n; i++) pc[i] = pa[i] + pb[i];
      else if (op == 1) for (size_t i = 0; i < n; i++) pc[i] = pa[i] - pb[i];
      else for (size_t i = 0; i < n; i++) pc[i] = pa[i] * pb[i];
    } else {
      size_t rows = n / last_d;
      for (size_t r = 0; r < rows; r++) {
        const double *ra = pa + r * last_d;
        double *rc = pc + r * last_d;
        if (op == 0) for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] + pb[c];
        else if (op == 1) for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] - pb[c];
        else for (size_t c = 0; c < last_d; c++) rc[c] = ra[c] * pb[c];
      }
    }
  }

  jyt_tensor_release(ac);
  jyt_tensor_release(bc);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_binop_core(const JytTensor *a, const JytTensor *b, int op) {
  return jyt_tensor_binop_core_dev(a, b, op, JYT_TENSOR_DEV_AUTO);
}

static JytTensor *jyt_tensor_relu_core_dev(const JytTensor *a, uint8_t storage_dev_override) {
  uint8_t st_dev = (storage_dev_override != JYT_TENSOR_DEV_AUTO) ? storage_dev_override : JYT_TENSOR_DEV_CPU;
  if (storage_dev_override == JYT_TENSOR_DEV_AUTO && a->device_pref == JYT_TENSOR_DEV_GPU) st_dev = JYT_TENSOR_DEV_GPU;
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, a->device_pref, st_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, st_dev);
  const JytTensor *ua = ac ? ac : a;
  size_t n = a->numel;
  if (a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    for (size_t i = 0; i < n; i++) pc[i] = pa[i] > 0.0f ? pa[i] : 0.0f;
  } else if (a->dtype == JYT_TENSOR_F64) {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
    for (size_t i = 0; i < n; i++) pc[i] = pa[i] > 0.0 ? pa[i] : 0.0;
  } else if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
    for (size_t i = 0; i < n; i++) {
      float v = is_bf16 ? jyt_bf16_to_f32(pa[i]) : jyt_f16_to_f32(pa[i]);
      float r = v > 0.0f ? v : 0.0f;
      pc[i] = is_bf16 ? jyt_f32_to_bf16(r) : jyt_f32_to_f16(r);
    }
  } else {
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    for (size_t i = 0; i < n; i++) pc[i] = pa[i] > 0 ? pa[i] : 0;
  }
  jyt_tensor_release(ac);
  return out;
}

static JytTensor *jyt_tensor_gelu_core_dev(const JytTensor *a, uint8_t storage_dev_override) {
  if (a->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.gelu expects a floating-point tensor");
    return NULL;
  }
  uint8_t st_dev = (storage_dev_override != JYT_TENSOR_DEV_AUTO) ? storage_dev_override : JYT_TENSOR_DEV_CPU;
  if (storage_dev_override == JYT_TENSOR_DEV_AUTO && a->device_pref == JYT_TENSOR_DEV_GPU) st_dev = JYT_TENSOR_DEV_GPU;
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, a->device_pref, st_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, st_dev);
  const JytTensor *ua = ac ? ac : a;
  size_t n = a->numel;
  const double c0 = 0.7978845608028654;
  const double c1 = 0.044715;
  if (a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    for (size_t i = 0; i < n; i++) {
      double x = (double)pa[i];
      double u = c0 * (x + c1 * x * x * x);
      pc[i] = (float)(0.5 * x * (1.0 + tanh(u)));
    }
  } else if (a->dtype == JYT_TENSOR_F64) {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
    for (size_t i = 0; i < n; i++) {
      double x = pa[i];
      double u = c0 * (x + c1 * x * x * x);
      pc[i] = 0.5 * x * (1.0 + tanh(u));
    }
  } else {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
    for (size_t i = 0; i < n; i++) {
      double x = (double)(is_bf16 ? jyt_bf16_to_f32(pa[i]) : jyt_f16_to_f32(pa[i]));
      double u = c0 * (x + c1 * x * x * x);
      float y = (float)(0.5 * x * (1.0 + tanh(u)));
      pc[i] = is_bf16 ? jyt_f32_to_bf16(y) : jyt_f32_to_f16(y);
    }
  }
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_scale_core_dev(const JytTensor *a, double scalar, uint8_t force_dev_override) {
  if (!isfinite(scalar)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.scale: non-finite scalar");
    return NULL;
  }
  uint8_t dev = (force_dev_override != JYT_TENSOR_DEV_AUTO) ? force_dev_override : a->device_pref;
  jyt_tensor_backends_ensure_for_dev(dev);
  uint8_t storage_dev = (dev == JYT_TENSOR_DEV_GPU) ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, dev, storage_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, storage_dev);
  const JytTensor *ua = ac ? ac : a;
  size_t n = a->numel;
  if (a->dtype == JYT_TENSOR_I64) {
    int64_t sc = (int64_t)scalar;
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    for (size_t i = 0; i < n; i++) pc[i] = pa[i] * sc;
  } else if (a->dtype == JYT_TENSOR_F32) {
    float sc = (float)scalar;
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
#if defined(__APPLE__)
    if (dev != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_vsmul_f) {
      jyt_tb.vdsp_vsmul_f(pa, 1, &sc, pc, 1, (unsigned long)n);
    } else
#endif
    {
      for (size_t i = 0; i < n; i++) pc[i] = pa[i] * sc;
    }
  } else if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
    float sc = (float)scalar;
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
    for (size_t i = 0; i < n; i++) {
      float v = (is_bf16 ? jyt_bf16_to_f32(pa[i]) : jyt_f16_to_f32(pa[i])) * sc;
      pc[i] = is_bf16 ? jyt_f32_to_bf16(v) : jyt_f32_to_f16(v);
    }
  } else {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
#if defined(__APPLE__)
    if (dev != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_vsmul_d) {
      jyt_tb.vdsp_vsmul_d(pa, 1, &scalar, pc, 1, (unsigned long)n);
    } else
#endif
    {
      for (size_t i = 0; i < n; i++) pc[i] = pa[i] * scalar;
    }
  }
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_scale_core(const JytTensor *a, double scalar) {
  return jyt_tensor_scale_core_dev(a, scalar, JYT_TENSOR_DEV_AUTO);
}

static JytTensor *jyt_tensor_softmax_core_dev(const JytTensor *a, uint8_t force_dev_override) {
  if (a->ndim == 0 || a->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.softmax expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  uint8_t req_dev = (force_dev_override != JYT_TENSOR_DEV_AUTO) ? force_dev_override : a->device_pref;
  jyt_tensor_backends_ensure_for_dev(req_dev);
  size_t es = jyt_tensor_dtype_size(a->dtype);
  int a_res = (a->is_contiguous && a->offset == 0 && a->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.softmax";
  work.dtype = a->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && a->dtype == JYT_TENSOR_F32);
  work.gpu_param_ok = 1;
  work.io_bytes = 2.0 * (double)a->numel * (double)es;
  work.non_resident_bytes = a_res ? 0.0 : (double)a->numel * (double)es;
  work.peak_buf_bytes = (double)a->numel * (double)es;
  work.numel = a->numel;
  work.all_resident = a_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) {
    jyt_tensor_record_dispatch(a->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, storage_dev);
  const JytTensor *ua = ac ? ac : a;
  size_t cols = (size_t)a->shape[a->ndim - 1];
  size_t rows = (cols > 0) ? (a->numel / cols) : 0u;
  const char *reason = pol.reason;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    void *mIn = (ua->offset == 0 && ua->storage->is_metal_shared) ? ua->storage->mtl_buffer : NULL;
    void *mOut = out->storage->is_metal_shared ? out->storage->mtl_buffer : NULL;
    if (jyt_metal_mps_softmax_f32(rows, cols, pa, mIn, pc, mOut)) {
      jyt_tensor_record_dispatch(a->dtype, dev, "metal_mps", reason, "");
      jyt_tensor_release(ac);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(ac);
      jyt_tensor_release(out);
      jyt_runtime_error("tensor.softmax: Metal MPS softmax failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  if (a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    for (size_t r = 0; r < rows; r++) {
      const float *in_r = pa + r * cols;
      float *out_r = pc + r * cols;
      float mx = in_r[0];
      for (size_t c = 1; c < cols; c++) if (in_r[c] > mx) mx = in_r[c];
      for (size_t c = 0; c < cols; c++) out_r[c] = in_r[c] - mx;
#if defined(__APPLE__)
      if (dev != JYT_TENSOR_DEV_SCALAR && jyt_tb.vvexpf_fn && cols <= (size_t)INT_MAX) {
        int n = (int)cols;
        jyt_tb.vvexpf_fn(out_r, out_r, &n);
      } else
#endif
      {
        for (size_t c = 0; c < cols; c++) out_r[c] = expf(out_r[c]);
      }
      double sum = 0.0;
      for (size_t c = 0; c < cols; c++) sum += (double)out_r[c];
      float inv = (sum > 0.0) ? (float)(1.0 / sum) : 0.0f;
      for (size_t c = 0; c < cols; c++) out_r[c] *= inv;
    }
  } else if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
    double *tmp = (double *)jyt_xmalloc(cols * sizeof(double));
    for (size_t r = 0; r < rows; r++) {
      const uint16_t *in_r = pa + r * cols;
      uint16_t *out_r = pc + r * cols;
      double mx = is_bf16 ? (double)jyt_bf16_to_f32(in_r[0]) : (double)jyt_f16_to_f32(in_r[0]);
      for (size_t c = 1; c < cols; c++) {
        double v = is_bf16 ? (double)jyt_bf16_to_f32(in_r[c]) : (double)jyt_f16_to_f32(in_r[c]);
        if (v > mx) mx = v;
      }
      double sum = 0.0;
      for (size_t c = 0; c < cols; c++) {
        double v = is_bf16 ? (double)jyt_bf16_to_f32(in_r[c]) : (double)jyt_f16_to_f32(in_r[c]);
        tmp[c] = exp(v - mx);
        sum += tmp[c];
      }
      double inv = (sum > 0.0) ? (1.0 / sum) : 0.0;
      for (size_t c = 0; c < cols; c++) {
        float fv = (float)(tmp[c] * inv);
        out_r[c] = is_bf16 ? jyt_f32_to_bf16(fv) : jyt_f32_to_f16(fv);
      }
    }
    free(tmp);
  } else {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
    for (size_t r = 0; r < rows; r++) {
      const double *in_r = pa + r * cols;
      double *out_r = pc + r * cols;
      double mx = in_r[0];
      for (size_t c = 1; c < cols; c++) if (in_r[c] > mx) mx = in_r[c];
      for (size_t c = 0; c < cols; c++) out_r[c] = in_r[c] - mx;
#if defined(__APPLE__)
      if (dev != JYT_TENSOR_DEV_SCALAR && jyt_tb.vvexp_fn && cols <= (size_t)INT_MAX) {
        int n = (int)cols;
        jyt_tb.vvexp_fn(out_r, out_r, &n);
      } else
#endif
      {
        for (size_t c = 0; c < cols; c++) out_r[c] = exp(out_r[c]);
      }
      double sum = 0.0;
      for (size_t c = 0; c < cols; c++) sum += out_r[c];
      double inv = (sum > 0.0) ? (1.0 / sum) : 0.0;
      for (size_t c = 0; c < cols; c++) out_r[c] *= inv;
    }
  }
  const char *bk = (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : (jyt_tb.accelerate_available ? "accelerate_amx" : "cpu_c11");
  jyt_tensor_record_dispatch(a->dtype, dev, bk, reason, reason);
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_softmax_core(const JytTensor *a) {
  return jyt_tensor_softmax_core_dev(a, JYT_TENSOR_DEV_AUTO);
}

static JytTensor *jyt_tensor_layer_norm_core_dev(const JytTensor *a, double eps, uint8_t force_dev_override) {
  if (a->ndim == 0 || a->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.layer_norm expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  uint8_t req_dev = (force_dev_override != JYT_TENSOR_DEV_AUTO) ? force_dev_override : a->device_pref;
  jyt_tensor_backends_ensure_for_dev(req_dev);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.layer_norm";
  work.dtype = a->dtype;
  work.gpu_dtype_ok = 0;
  work.gpu_param_ok = 1;
  work.numel = a->numel;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok && req_dev == JYT_TENSOR_DEV_AUTO) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.ok ? pol.effective_dev : req_dev;
  const char *reason = pol.ok ? pol.reason : "forced_cpu";
  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev, JYT_TENSOR_DEV_CPU, 0);
  if (!out) return NULL;
  if (a->numel == 0) {
    jyt_tensor_record_dispatch(a->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, JYT_TENSOR_DEV_CPU);
  const JytTensor *ua = ac ? ac : a;
  size_t cols = (size_t)a->shape[a->ndim - 1];
  size_t rows = (cols > 0) ? (a->numel / cols) : 0u;

  if (a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    for (size_t r = 0; r < rows; r++) {
      const float *in_r = pa + r * cols;
      float *out_r = pc + r * cols;
      double mean = 0.0;
      for (size_t c = 0; c < cols; c++) mean += (double)in_r[c];
      mean /= (double)cols;
      double var = 0.0;
      for (size_t c = 0; c < cols; c++) {
        double d = (double)in_r[c] - mean;
        var += d * d;
      }
      var /= (double)cols;
      double inv_std = 1.0 / sqrt(var + eps);
      for (size_t c = 0; c < cols; c++) out_r[c] = (float)(((double)in_r[c] - mean) * inv_std);
    }
  } else if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == JYT_TENSOR_BF16);
    for (size_t r = 0; r < rows; r++) {
      const uint16_t *in_r = pa + r * cols;
      uint16_t *out_r = pc + r * cols;
      double mean = 0.0;
      for (size_t c = 0; c < cols; c++) mean += is_bf16 ? (double)jyt_bf16_to_f32(in_r[c]) : (double)jyt_f16_to_f32(in_r[c]);
      mean /= (double)cols;
      double var = 0.0;
      for (size_t c = 0; c < cols; c++) {
        double v = is_bf16 ? (double)jyt_bf16_to_f32(in_r[c]) : (double)jyt_f16_to_f32(in_r[c]);
        double d = v - mean;
        var += d * d;
      }
      var /= (double)cols;
      double inv_std = 1.0 / sqrt(var + eps);
      for (size_t c = 0; c < cols; c++) {
        double v = is_bf16 ? (double)jyt_bf16_to_f32(in_r[c]) : (double)jyt_f16_to_f32(in_r[c]);
        float fv = (float)((v - mean) * inv_std);
        out_r[c] = is_bf16 ? jyt_f32_to_bf16(fv) : jyt_f32_to_f16(fv);
      }
    }
  } else {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
    for (size_t r = 0; r < rows; r++) {
      const double *in_r = pa + r * cols;
      double *out_r = pc + r * cols;
      double mean = 0.0;
      for (size_t c = 0; c < cols; c++) mean += in_r[c];
      mean /= (double)cols;
      double var = 0.0;
      for (size_t c = 0; c < cols; c++) {
        double d = in_r[c] - mean;
        var += d * d;
      }
      var /= (double)cols;
      double inv_std = 1.0 / sqrt(var + eps);
      for (size_t c = 0; c < cols; c++) out_r[c] = (in_r[c] - mean) * inv_std;
    }
  }
  jyt_tensor_record_dispatch(a->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_c11", reason, reason);
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_layer_norm_core(const JytTensor *a, double eps) {
  return jyt_tensor_layer_norm_core_dev(a, eps, JYT_TENSOR_DEV_AUTO);
}

