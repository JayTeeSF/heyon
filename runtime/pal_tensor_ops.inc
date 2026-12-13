// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Phase 2: Fused Transformer / LLM Primitives, Quantization (INT8/INT4),
 * and Lazy Graph Capture / Single-Command-Buffer Metal 4 Fusion
 * ============================================================================ */

#if defined(__APPLE__)
typedef struct JytMtlBinopParams { uint64_t n; uint64_t b_mod; uint32_t op; uint32_t _pad; } JytMtlBinopParams;
typedef struct JytMtlScaleParams { uint64_t n; float scalar; uint32_t _pad; } JytMtlScaleParams;
typedef struct JytMtlNormParams { uint64_t rows; uint64_t cols; float eps; uint32_t flags; } JytMtlNormParams;
typedef struct JytMtlAdamWParams {
  uint64_t n; float lr; float beta1; float beta2; float eps; float weight_decay; float inv_bc1; float inv_bc2; uint32_t _pad;
} JytMtlAdamWParams;
typedef struct JytMtlFlashAttnParams {
  uint32_t B; uint32_t Tq; uint32_t Tk; uint32_t D; uint32_t Dv; float scale; uint32_t causal;
} JytMtlFlashAttnParams;
typedef struct JytMtlQuantGemmParams {
  uint32_t B; uint32_t M; uint32_t N; uint32_t K; uint32_t group_size; uint32_t num_groups;
} JytMtlQuantGemmParams;
typedef struct JytMtlDequantParams {
  uint64_t rows; uint64_t cols; uint64_t num_groups; uint32_t group_size; uint32_t _pad;
} JytMtlDequantParams;

static int jyt_metal_commit_and_wait(void *cb) {
  typedef void (*VoidNoArgFn)(void *, void *);
  typedef void *(*ObjNoArgFn)(void *, void *);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_commit);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_waitUntilCompleted);
  return ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_error) == NULL;
}
#endif

/* ----------------------------------------------------------------------------
 * 1. FlashAttention-2: O(T) Tiled Online-Softmax Attention (CPU + Metal 4 GPU)
 * ---------------------------------------------------------------------------- */

static JytTensor *jyt_tensor_flash_attention_core(const JytTensor *q, const JytTensor *k, const JytTensor *v, int causal) {
  jyt_tensor_backends_ensure();
  if ((q->ndim != 2 && q->ndim != 3) || q->ndim != k->ndim || q->ndim != v->ndim ||
      q->dtype != k->dtype || q->dtype != v->dtype || !jyt_tensor_is_float_dtype(q->dtype)) {
    jyt_runtime_error("tensor.flash_attention expects matching 2D [T,D] or 3D [B,T,D] float tensors");
    return NULL;
  }
  size_t batch = (q->ndim == 3) ? (size_t)q->shape[0] : 1u;
  size_t Tq = (size_t)q->shape[q->ndim - 2];
  size_t D = (size_t)q->shape[q->ndim - 1];
  size_t Tk = (size_t)k->shape[k->ndim - 2];
  size_t Dv = (size_t)v->shape[v->ndim - 1];
  if ((size_t)k->shape[k->ndim - 1] != D || (size_t)v->shape[v->ndim - 2] != Tk ||
      (q->ndim == 3 && (k->shape[0] != q->shape[0] || v->shape[0] != q->shape[0]))) {
    jyt_runtime_error("tensor.flash_attention dimension mismatch");
    return NULL;
  }

  uint8_t req_dev = q->device_pref;
  if (k->device_pref == JYT_TENSOR_DEV_GPU || v->device_pref == JYT_TENSOR_DEV_GPU) req_dev = JYT_TENSOR_DEV_GPU;
  else if (req_dev == JYT_TENSOR_DEV_AUTO && k->device_pref != JYT_TENSOR_DEV_AUTO) req_dev = k->device_pref;
  else if (req_dev == JYT_TENSOR_DEV_AUTO && v->device_pref != JYT_TENSOR_DEV_AUTO) req_dev = v->device_pref;
  int64_t out_shape[3];
  if (q->ndim == 2) { out_shape[0] = (int64_t)Tq; out_shape[1] = (int64_t)Dv; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)Tq; out_shape[2] = (int64_t)Dv; }

  size_t work_ops = 2u * batch * Tq * Tk * (D + Dv);
  size_t es = jyt_tensor_dtype_size(q->dtype);
  double q_b = (double)q->numel * (double)es, k_b = (double)k->numel * (double)es, v_b = (double)v->numel * (double)es;
  int q_res = (q->is_contiguous && q->offset == 0 && q->storage->is_metal_shared);
  int k_res = (k->is_contiguous && k->offset == 0 && k->storage->is_metal_shared);
  int v_res = (v->is_contiguous && v->offset == 0 && v->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_FLASH_ATTN;
  work.op_name = "tensor.flash_attention";
  work.dtype = q->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (q->dtype == JYT_TENSOR_F32 || q->dtype == JYT_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.flops = (double)work_ops;
  work.io_bytes = q_b + k_b + v_b;
  work.non_resident_bytes = (q_res ? 0.0 : q_b) + (k_res ? 0.0 : k_b) + (v_res ? 0.0 : v_b);
  work.peak_buf_bytes = q_b > k_b ? (q_b > v_b ? q_b : v_b) : (k_b > v_b ? k_b : v_b);
  work.all_resident = (q_res && k_res && v_res);
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  JytTensor *out = jyt_tensor_alloc_new_with_storage(q->ndim, out_shape, q->dtype, out_dev, storage_dev, (Tq == 0 || Tk == 0 || Dv == 0));
  if (!out) return NULL;
  if (batch == 0 || Tq == 0 || Tk == 0 || D == 0 || Dv == 0) {
    jyt_tensor_record_dispatch(q->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }

  JytTensor *qc = q->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(q, q->dtype, storage_dev);
  JytTensor *kc = k->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(k, k->dtype, storage_dev);
  JytTensor *vc = v->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(v, v->dtype, storage_dev);
  const JytTensor *uq = qc ? qc : q;
  const JytTensor *uk = kc ? kc : k;
  const JytTensor *uv = vc ? vc : v;
  double scale = 1.0 / sqrt((double)D);

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available) {
    int ran_gpu = 0;
    if (jyt_metal_shaders_ensure()) {
      void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
      JytMtlReleaseList rlist = {NULL, 0, 0};
      size_t oq = 0, ok_b = 0, ov = 0, oo = 0;
      void *bq = jyt_metal_tensor_buffer(uq, &rlist, &oq);
      void *bk = jyt_metal_tensor_buffer(uk, &rlist, &ok_b);
      void *bv = jyt_metal_tensor_buffer(uv, &rlist, &ov);
      void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
      void *pso = (q->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_flash_attn_f16 : jyt_tb.pso_flash_attn_f32;
      if (bq && bk && bv && bo && pso) {
        typedef void *(*ObjNoArgFn)(void *, void *);
        void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
        void *bufs[4] = { bq, bk, bv, bo };
        size_t offs[4] = { oq, ok_b, ov, oo };
        JytMtlFlashAttnParams params = {
          (uint32_t)batch, (uint32_t)Tq, (uint32_t)Tk, (uint32_t)D, (uint32_t)Dv,
          (float)scale, (uint32_t)(causal ? 1u : 0u)
        };
        JytMtlSize grid_tg = { Tq, batch, 1u };
        JytMtlSize tg_sz = { 64u, 1u, 1u };
        jyt_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 4u, &params, sizeof(params), 4u);
        if (jyt_metal_commit_and_wait(cb)) {
          if (!out->storage->is_metal_shared) {
            const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
            memcpy(out->storage->data, src, out->storage->byte_len);
          }
          ran_gpu = 1;
          jyt_tensor_record_dispatch(q->dtype, dev, (q->dtype == JYT_TENSOR_F16) ? "metal_flash_attn_f16" : "metal_flash_attn", reason, "");
        }
      }
      jyt_mtl_release_list_drain(&rlist);
      if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    }
    if (ran_gpu) goto done;
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(qc); jyt_tensor_release(kc); jyt_tensor_release(vc); jyt_tensor_release(out);
      jyt_runtime_error("tensor.flash_attention: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  /* CPU Tiled Online-Softmax FlashAttention-2: O(Bc + Dv) scratch memory (ZERO O(T^2) allocation!). */
  const size_t BC = 64u;
  double tile_scores[64];
  double *acc = (double *)jyt_xmalloc(Dv * sizeof(double));
  for (size_t b = 0; b < batch; b++) {
    for (size_t i = 0; i < Tq; i++) {
      size_t k_limit = causal ? (i + 1u < Tk ? i + 1u : Tk) : Tk;
      double m_i = -1.0e300;
      double l_i = 0.0;
      memset(acc, 0, Dv * sizeof(double));
      size_t q_base = uq->offset + (b * Tq + i) * D;
      for (size_t j0 = 0; j0 < k_limit; j0 += BC) {
        size_t blk = (k_limit - j0 < BC) ? (k_limit - j0) : BC;
        double m_ij = -1.0e300;
        for (size_t t = 0; t < blk; t++) {
          size_t k_base = uk->offset + (b * Tk + j0 + t) * D;
          double dot = 0.0;
          if (q->dtype == JYT_TENSOR_F64) {
            const double *qp = (const double *)uq->storage->data + q_base;
            const double *kp = (const double *)uk->storage->data + k_base;
            for (size_t d = 0; d < D; d++) dot += qp[d] * kp[d];
          } else if (q->dtype == JYT_TENSOR_F32) {
            const float *qp = (const float *)uq->storage->data + q_base;
            const float *kp = (const float *)uk->storage->data + k_base;
            for (size_t d = 0; d < D; d++) dot += (double)qp[d] * (double)kp[d];
          } else {
            for (size_t d = 0; d < D; d++) {
              dot += jyt_tensor_read_elem_f64(uq, q_base + d) * jyt_tensor_read_elem_f64(uk, k_base + d);
            }
          }
          double sc = dot * scale;
          tile_scores[t] = sc;
          if (sc > m_ij) m_ij = sc;
        }
        double m_new = (j0 == 0) ? m_ij : (m_i > m_ij ? m_i : m_ij);
        double alpha = (j0 == 0) ? 0.0 : exp(m_i - m_new);
        if (j0 > 0) {
          for (size_t d = 0; d < Dv; d++) acc[d] *= alpha;
        }
        double l_ij = 0.0;
        for (size_t t = 0; t < blk; t++) {
          double p = exp(tile_scores[t] - m_new);
          l_ij += p;
          size_t v_base = uv->offset + (b * Tk + j0 + t) * Dv;
          if (q->dtype == JYT_TENSOR_F64) {
            const double *vp = (const double *)uv->storage->data + v_base;
            for (size_t d = 0; d < Dv; d++) acc[d] += p * vp[d];
          } else if (q->dtype == JYT_TENSOR_F32) {
            const float *vp = (const float *)uv->storage->data + v_base;
            for (size_t d = 0; d < Dv; d++) acc[d] += p * (double)vp[d];
          } else {
            for (size_t d = 0; d < Dv; d++) acc[d] += p * jyt_tensor_read_elem_f64(uv, v_base + d);
          }
        }
        l_i = l_i * alpha + l_ij;
        m_i = m_new;
      }
      double inv_l = (l_i > 0.0) ? (1.0 / l_i) : 0.0;
      size_t o_base = (b * Tq + i) * Dv;
      for (size_t d = 0; d < Dv; d++) jyt_tensor_write_elem_f64(out, o_base + d, acc[d] * inv_l);
    }
  }
  free(acc);
  jyt_tensor_record_dispatch(q->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar_flash_attn" : "cpu_tiled_flash_attn", reason, reason);

#if defined(__APPLE__)
done:
#endif
  jyt_tensor_release(qc);
  jyt_tensor_release(kc);
  jyt_tensor_release(vc);
  jyt_tensor_cooperative_yield(work_ops);
  if (!jyt_tensor_check_finite_buffer(out)) {
    jyt_tensor_release(out);
    return NULL;
  }
  return out;
}

JytValue *jyt_llvm_tensor_flash_attention_value(JytValue *q_v, JytValue *k_v, JytValue *v_v, int64_t causal) {
  JytTensor *q = jyt_tensor_require(q_v, "flash_attention");
  JytTensor *k = jyt_tensor_require(k_v, "flash_attention");
  JytTensor *v = jyt_tensor_require(v_v, "flash_attention");
  if (!q || !k || !v) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_flash_attention_core(q, k, v, causal != 0)));
}

/* ----------------------------------------------------------------------------
 * 2. Fused RMSNorm, LayerNorm+Residual, SiLU, SwiGLU, and AdamW
 * ---------------------------------------------------------------------------- */

static JytTensor *jyt_tensor_rms_norm_core_dev(const JytTensor *x, const JytTensor *w, double eps, uint8_t force_dev_override) {
  jyt_tensor_backends_ensure();
  if (x->ndim == 0 || !jyt_tensor_is_float_dtype(x->dtype)) {
    jyt_runtime_error("tensor.rms_norm expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  size_t cols = (size_t)x->shape[x->ndim - 1];
  size_t rows = (cols > 0) ? (x->numel / cols) : 0u;
  if (w && (w->ndim != 1 || (size_t)w->shape[0] != cols || w->dtype != x->dtype)) {
    jyt_runtime_error("tensor.rms_norm: weight must be 1D [D] matching x dtype and last dimension");
    return NULL;
  }
  uint8_t req_dev = (force_dev_override != JYT_TENSOR_DEV_AUTO) ? force_dev_override : x->device_pref;
  size_t es = jyt_tensor_dtype_size(x->dtype);
  int x_res = (x->is_contiguous && x->offset == 0 && x->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.rms_norm";
  work.dtype = x->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (x->dtype == JYT_TENSOR_F32 || x->dtype == JYT_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 2.0 * (double)x->numel * (double)es;
  work.non_resident_bytes = x_res ? 0.0 : (double)x->numel * (double)es;
  work.peak_buf_bytes = (double)x->numel * (double)es;
  work.numel = x->numel;
  work.all_resident = x_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  JytTensor *out = jyt_tensor_alloc_new_with_storage(x->ndim, x->shape, x->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (x->numel == 0) {
    jyt_tensor_record_dispatch(x->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  JytTensor *xc = x->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(x, x->dtype, storage_dev);
  JytTensor *wc = (w && !w->is_contiguous) ? jyt_tensor_make_contiguous_copy(w, w->dtype, storage_dev) : NULL;
  const JytTensor *ux = xc ? xc : x;
  const JytTensor *uw = wc ? wc : w;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && jyt_metal_shaders_ensure()) {
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    size_t ox = 0, ow = 0, oo = 0;
    void *bx = jyt_metal_tensor_buffer(ux, &rlist, &ox);
    void *bw = uw ? jyt_metal_tensor_buffer(uw, &rlist, &ow) : bx;
    void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (x->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_rms_norm_f16 : jyt_tb.pso_rms_norm_f32;
    int ran = 0;
    if (bx && bw && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
      void *bufs[3] = { bx, bw, bo };
      size_t offs[3] = { ox, uw ? ow : ox, oo };
      JytMtlNormParams p = { (uint64_t)rows, (uint64_t)cols, (float)eps, uw ? 1u : 0u };
      JytMtlSize grid_tg = { rows, 1u, 1u };
      JytMtlSize tg_sz = { 256u, 1u, 1u };
      jyt_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 3u, &p, sizeof(p), 3u);
      if (jyt_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        jyt_tensor_record_dispatch(x->dtype, dev, (x->dtype == JYT_TENSOR_F16) ? "metal_rms_norm_f16" : "metal_rms_norm", reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) {
      jyt_tensor_release(xc); jyt_tensor_release(wc);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(xc); jyt_tensor_release(wc); jyt_tensor_release(out);
      jyt_runtime_error("tensor.rms_norm: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  for (size_t r = 0; r < rows; r++) {
    double ss = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double v = jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c);
      ss += v * v;
    }
    double inv_rms = 1.0 / sqrt(ss / (double)cols + eps);
    for (size_t c = 0; c < cols; c++) {
      double v = jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) * inv_rms;
      if (uw) v *= jyt_tensor_read_elem_f64(uw, uw->offset + c);
      jyt_tensor_write_elem_f64(out, r * cols + c, v);
    }
  }
  jyt_tensor_record_dispatch(x->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  jyt_tensor_release(xc);
  jyt_tensor_release(wc);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_rms_norm_core(const JytTensor *x, const JytTensor *w, double eps) {
  return jyt_tensor_rms_norm_core_dev(x, w, eps, JYT_TENSOR_DEV_AUTO);
}

JytValue *jyt_llvm_tensor_rms_norm_value(JytValue *x_v, JytValue *w_v, double eps) {
  JytTensor *x = jyt_tensor_require(x_v, "rms_norm");
  if (!x) return jyt_llvm_box_value(jyt_nil());
  JytTensor *w = NULL;
  if (w_v && ((uintptr_t)w_v & 1u) == 0u && w_v->kind != JYT_NIL) {
    w = jyt_tensor_require(w_v, "rms_norm");
    if (!w) return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_rms_norm_core(x, w, eps)));
}

static JytTensor *jyt_tensor_layer_norm_residual_core(const JytTensor *x, const JytTensor *res,
                                                      const JytTensor *gamma, const JytTensor *beta, double eps) {
  jyt_tensor_backends_ensure();
  if (x->ndim == 0 || !jyt_tensor_is_float_dtype(x->dtype) ||
      !jyt_tensor_same_shape(x, res) || x->dtype != res->dtype) {
    jyt_runtime_error("tensor.layer_norm_residual expects matching floating-point x and residual tensors");
    return NULL;
  }
  size_t cols = (size_t)x->shape[x->ndim - 1];
  size_t rows = (cols > 0) ? (x->numel / cols) : 0u;
  if (gamma && (gamma->ndim != 1 || (size_t)gamma->shape[0] != cols || gamma->dtype != x->dtype)) {
    jyt_runtime_error("tensor.layer_norm_residual: gamma must be 1D [D] matching x");
    return NULL;
  }
  if (beta && (beta->ndim != 1 || (size_t)beta->shape[0] != cols || beta->dtype != x->dtype)) {
    jyt_runtime_error("tensor.layer_norm_residual: beta must be 1D [D] matching x");
    return NULL;
  }
  uint8_t req_dev = (res->device_pref == JYT_TENSOR_DEV_GPU) ? JYT_TENSOR_DEV_GPU : x->device_pref;
  size_t es = jyt_tensor_dtype_size(x->dtype);
  int all_res = (x->is_contiguous && x->offset == 0 && x->storage->is_metal_shared &&
                 res->is_contiguous && res->offset == 0 && res->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.layer_norm_residual";
  work.dtype = x->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (x->dtype == JYT_TENSOR_F32 || x->dtype == JYT_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 3.0 * (double)x->numel * (double)es;
  work.non_resident_bytes = all_res ? 0.0 : 2.0 * (double)x->numel * (double)es;
  work.peak_buf_bytes = (double)x->numel * (double)es;
  work.numel = x->numel;
  work.all_resident = all_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  JytTensor *out = jyt_tensor_alloc_new_with_storage(x->ndim, x->shape, x->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (x->numel == 0) {
    jyt_tensor_record_dispatch(x->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  JytTensor *xc = x->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(x, x->dtype, storage_dev);
  JytTensor *rc = res->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(res, res->dtype, storage_dev);
  JytTensor *gc = (gamma && !gamma->is_contiguous) ? jyt_tensor_make_contiguous_copy(gamma, gamma->dtype, storage_dev) : NULL;
  JytTensor *bc = (beta && !beta->is_contiguous) ? jyt_tensor_make_contiguous_copy(beta, beta->dtype, storage_dev) : NULL;
  const JytTensor *ux = xc ? xc : x;
  const JytTensor *ur = rc ? rc : res;
  const JytTensor *ug = gc ? gc : gamma;
  const JytTensor *ub = bc ? bc : beta;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && jyt_metal_shaders_ensure()) {
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    size_t ox = 0, ores = 0, og = 0, ob = 0, oo = 0;
    void *bx = jyt_metal_tensor_buffer(ux, &rlist, &ox);
    void *bres = jyt_metal_tensor_buffer(ur, &rlist, &ores);
    void *bg = ug ? jyt_metal_tensor_buffer(ug, &rlist, &og) : bx;
    void *bb = ub ? jyt_metal_tensor_buffer(ub, &rlist, &ob) : bx;
    void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (x->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_layer_norm_res_f16 : jyt_tb.pso_layer_norm_res_f32;
    int ran = 0;
    if (bx && bres && bg && bb && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
      void *bufs[5] = { bx, bres, bg, bb, bo };
      size_t offs[5] = { ox, ores, ug ? og : ox, ub ? ob : ox, oo };
      uint32_t flags = (ug ? 1u : 0u) | (ub ? 2u : 0u);
      JytMtlNormParams p = { (uint64_t)rows, (uint64_t)cols, (float)eps, flags };
      JytMtlSize grid_tg = { rows, 1u, 1u };
      JytMtlSize tg_sz = { 256u, 1u, 1u };
      jyt_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 5u, &p, sizeof(p), 5u);
      if (jyt_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        jyt_tensor_record_dispatch(x->dtype, dev, "metal_layer_norm_residual", reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) {
      jyt_tensor_release(xc); jyt_tensor_release(rc); jyt_tensor_release(gc); jyt_tensor_release(bc);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(xc); jyt_tensor_release(rc); jyt_tensor_release(gc); jyt_tensor_release(bc); jyt_tensor_release(out);
      jyt_runtime_error("tensor.layer_norm_residual: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  for (size_t r = 0; r < rows; r++) {
    double mean = 0.0;
    for (size_t c = 0; c < cols; c++) {
      mean += jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) +
              jyt_tensor_read_elem_f64(ur, ur->offset + r * cols + c);
    }
    mean /= (double)cols;
    double var = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double h = jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) +
                 jyt_tensor_read_elem_f64(ur, ur->offset + r * cols + c);
      double d = h - mean;
      var += d * d;
    }
    var /= (double)cols;
    double inv_std = 1.0 / sqrt(var + eps);
    for (size_t c = 0; c < cols; c++) {
      double h = jyt_tensor_read_elem_f64(ux, ux->offset + r * cols + c) +
                 jyt_tensor_read_elem_f64(ur, ur->offset + r * cols + c);
      double y = (h - mean) * inv_std;
      if (ug) y *= jyt_tensor_read_elem_f64(ug, ug->offset + c);
      if (ub) y += jyt_tensor_read_elem_f64(ub, ub->offset + c);
      jyt_tensor_write_elem_f64(out, r * cols + c, y);
    }
  }
  jyt_tensor_record_dispatch(x->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  jyt_tensor_release(xc); jyt_tensor_release(rc); jyt_tensor_release(gc); jyt_tensor_release(bc);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

JytValue *jyt_llvm_tensor_layer_norm_residual_value(JytValue *x_v, JytValue *res_v, JytValue *gamma_v, JytValue *beta_v, double eps) {
  JytTensor *x = jyt_tensor_require(x_v, "layer_norm_residual");
  JytTensor *res = jyt_tensor_require(res_v, "layer_norm_residual");
  if (!x || !res) return jyt_llvm_box_value(jyt_nil());
  JytTensor *gamma = NULL, *beta = NULL;
  if (gamma_v && ((uintptr_t)gamma_v & 1u) == 0u && gamma_v->kind != JYT_NIL) {
    gamma = jyt_tensor_require(gamma_v, "layer_norm_residual");
    if (!gamma) return jyt_llvm_box_value(jyt_nil());
  }
  if (beta_v && ((uintptr_t)beta_v & 1u) == 0u && beta_v->kind != JYT_NIL) {
    beta = jyt_tensor_require(beta_v, "layer_norm_residual");
    if (!beta) return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_layer_norm_residual_core(x, res, gamma, beta, eps)));
}

static JytTensor *jyt_tensor_silu_core_dev(const JytTensor *a, uint8_t force_dev_override) {
  jyt_tensor_backends_ensure();
  if (!jyt_tensor_is_float_dtype(a->dtype)) {
    jyt_runtime_error("tensor.silu expects a floating-point tensor");
    return NULL;
  }
  uint8_t req_dev = (force_dev_override != JYT_TENSOR_DEV_AUTO) ? force_dev_override : a->device_pref;
  size_t es = jyt_tensor_dtype_size(a->dtype);
  int a_res = (a->is_contiguous && a->offset == 0 && a->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.silu";
  work.dtype = a->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (a->dtype == JYT_TENSOR_F32 || a->dtype == JYT_TENSOR_F16));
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
  const char *reason = pol.reason;

  JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) {
    jyt_tensor_record_dispatch(a->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, storage_dev);
  const JytTensor *ua = ac ? ac : a;
#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && jyt_metal_shaders_ensure()) {
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    size_t oa = 0, oo = 0;
    void *ba = jyt_metal_tensor_buffer(ua, &rlist, &oa);
    void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (a->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_silu_f16 : jyt_tb.pso_silu_f32;
    int ran = 0;
    if (ba && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
      void *bufs[2] = { ba, bo };
      size_t offs[2] = { oa, oo };
      uint64_t un = (uint64_t)a->numel;
      jyt_metal_encode_1d_dispatch(cb, pso, a->numel, bufs, offs, 2u, &un, sizeof(un), 2u);
      if (jyt_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        jyt_tensor_record_dispatch(a->dtype, dev, "metal_silu", reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) {
      jyt_tensor_release(ac);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(ac); jyt_tensor_release(out);
      jyt_runtime_error("tensor.silu: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif
  for (size_t i = 0; i < a->numel; i++) {
    double x = jyt_tensor_read_elem_f64(ua, ua->offset + i);
    jyt_tensor_write_elem_f64(out, i, x / (1.0 + exp(-x)));
  }
  jyt_tensor_record_dispatch(a->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_silu_core(const JytTensor *a) {
  return jyt_tensor_silu_core_dev(a, JYT_TENSOR_DEV_AUTO);
}

JytValue *jyt_llvm_tensor_silu_value(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "silu");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_silu_core(a)));
}

static JytTensor *jyt_tensor_swiglu_core_dev(const JytTensor *gate, const JytTensor *up, uint8_t force_dev_override) {
  jyt_tensor_backends_ensure();
  if (!jyt_tensor_same_shape(gate, up) || gate->dtype != up->dtype || !jyt_tensor_is_float_dtype(gate->dtype)) {
    jyt_runtime_error("tensor.swiglu expects matching floating-point gate and up tensors");
    return NULL;
  }
  uint8_t req_dev = (up->device_pref == JYT_TENSOR_DEV_GPU) ? JYT_TENSOR_DEV_GPU : gate->device_pref;
  if (force_dev_override != JYT_TENSOR_DEV_AUTO) req_dev = force_dev_override;
  size_t es = jyt_tensor_dtype_size(gate->dtype);
  int all_res = (gate->is_contiguous && gate->offset == 0 && gate->storage->is_metal_shared &&
                 up->is_contiguous && up->offset == 0 && up->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.swiglu";
  work.dtype = gate->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (gate->dtype == JYT_TENSOR_F32 || gate->dtype == JYT_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 3.0 * (double)gate->numel * (double)es;
  work.non_resident_bytes = all_res ? 0.0 : 2.0 * (double)gate->numel * (double)es;
  work.peak_buf_bytes = (double)gate->numel * (double)es;
  work.numel = gate->numel;
  work.all_resident = all_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  JytTensor *out = jyt_tensor_alloc_new_with_storage(gate->ndim, gate->shape, gate->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (gate->numel == 0) {
    jyt_tensor_record_dispatch(gate->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  JytTensor *gc = gate->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(gate, gate->dtype, storage_dev);
  JytTensor *uc = up->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(up, up->dtype, storage_dev);
  const JytTensor *ug = gc ? gc : gate;
  const JytTensor *uu = uc ? uc : up;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && jyt_metal_shaders_ensure()) {
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    size_t og = 0, ou = 0, oo = 0;
    void *bg = jyt_metal_tensor_buffer(ug, &rlist, &og);
    void *bu = jyt_metal_tensor_buffer(uu, &rlist, &ou);
    void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (gate->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_swiglu_f16 : jyt_tb.pso_swiglu_f32;
    int ran = 0;
    if (bg && bu && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
      void *bufs[3] = { bg, bu, bo };
      size_t offs[3] = { og, ou, oo };
      uint64_t un = (uint64_t)gate->numel;
      jyt_metal_encode_1d_dispatch(cb, pso, gate->numel, bufs, offs, 3u, &un, sizeof(un), 3u);
      if (jyt_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        jyt_tensor_record_dispatch(gate->dtype, dev, (gate->dtype == JYT_TENSOR_F16) ? "metal_swiglu_f16" : "metal_swiglu", reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) {
      jyt_tensor_release(gc); jyt_tensor_release(uc);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(gc); jyt_tensor_release(uc); jyt_tensor_release(out);
      jyt_runtime_error("tensor.swiglu: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  if (gate->dtype == JYT_TENSOR_F32) {
    const float *pg = (const float *)ug->storage->data + ug->offset;
    const float *pu = (const float *)uu->storage->data + uu->offset;
    float *po = (float *)out->storage->data;
    for (size_t i = 0; i < gate->numel; i++) {
      float g = pg[i];
      po[i] = (g / (1.0f + expf(-g))) * pu[i];
    }
  } else {
    for (size_t i = 0; i < gate->numel; i++) {
      double g = jyt_tensor_read_elem_f64(ug, ug->offset + i);
      double u = jyt_tensor_read_elem_f64(uu, uu->offset + i);
      jyt_tensor_write_elem_f64(out, i, (g / (1.0 + exp(-g))) * u);
    }
  }
  jyt_tensor_record_dispatch(gate->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  jyt_tensor_release(gc);
  jyt_tensor_release(uc);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_swiglu_core(const JytTensor *gate, const JytTensor *up) {
  return jyt_tensor_swiglu_core_dev(gate, up, JYT_TENSOR_DEV_AUTO);
}

JytValue *jyt_llvm_tensor_swiglu_value(JytValue *gate_v, JytValue *up_v) {
  JytTensor *g = jyt_tensor_require(gate_v, "swiglu");
  JytTensor *u = jyt_tensor_require(up_v, "swiglu");
  if (!g || !u) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_swiglu_core(g, u)));
}

/* Fused 1-pass COW-safe AdamW step: returns {param, m, v} with zero intermediate allocations. */
JytValue *jyt_llvm_tensor_adamw_step_value(JytValue *param_v, JytValue *grad_v, JytValue *m_v, JytValue *v_v,
                                           double lr, double beta1, double beta2, double eps,
                                           double weight_decay, int64_t step) {
  JytTensor *p = jyt_tensor_require(param_v, "adamw_step");
  JytTensor *g = jyt_tensor_require(grad_v, "adamw_step");
  JytTensor *m = jyt_tensor_require(m_v, "adamw_step");
  JytTensor *v = jyt_tensor_require(v_v, "adamw_step");
  if (!p || !g || !m || !v) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_same_shape(p, g) || !jyt_tensor_same_shape(p, m) || !jyt_tensor_same_shape(p, v) ||
      p->dtype != g->dtype || p->dtype != m->dtype || p->dtype != v->dtype ||
      !jyt_tensor_is_float_dtype(p->dtype)) {
    jyt_runtime_error("tensor.adamw_step: param/grad/m/v must have matching floating-point shapes and dtypes");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (step < 1) step = 1;
  if (!isfinite(lr) || !isfinite(beta1) || !isfinite(beta2) || !isfinite(eps) || !isfinite(weight_decay)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.adamw_step: non-finite hyperparameter");
    return jyt_llvm_box_value(jyt_nil());
  }

  jyt_tensor_backends_ensure();
  double bc1 = 1.0 - pow(beta1, (double)step);
  double bc2 = 1.0 - pow(beta2, (double)step);
  double inv_bc1 = (bc1 > 0.0) ? (1.0 / bc1) : 1.0;
  double inv_bc2 = (bc2 > 0.0) ? (1.0 / bc2) : 1.0;
  uint8_t req_dev = p->device_pref;
  size_t es = jyt_tensor_dtype_size(p->dtype);
  int p_res = (p->is_contiguous && p->offset == 0 && p->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.adamw_step";
  work.dtype = p->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && p->dtype == JYT_TENSOR_F32);
  work.gpu_param_ok = 1;
  work.io_bytes = 7.0 * (double)p->numel * (double)es;
  work.non_resident_bytes = p_res ? 0.0 : 4.0 * (double)p->numel * (double)es;
  work.peak_buf_bytes = (double)p->numel * (double)es;
  work.numel = p->numel;
  work.all_resident = p_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  JytTensor *pc = p->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(p, p->dtype, storage_dev);
  JytTensor *gc = g->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(g, g->dtype, storage_dev);
  JytTensor *mc = m->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(m, m->dtype, storage_dev);
  JytTensor *vc = v->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(v, v->dtype, storage_dev);
  const JytTensor *up = pc ? pc : p;
  const JytTensor *ug = gc ? gc : g;
  const JytTensor *um = mc ? mc : m;
  const JytTensor *uv = vc ? vc : v;

  /* Perceus unique-owner COW check (L-ACT-36 atomic RC safe). */
  int cow_p = (!pc && p->is_contiguous && p->offset == 0 &&
               atomic_load_explicit(&p->refs, memory_order_acquire) == 1u &&
               atomic_load_explicit(&p->storage->refs, memory_order_acquire) == 1u);
  int cow_m = (!mc && m->is_contiguous && m->offset == 0 &&
               atomic_load_explicit(&m->refs, memory_order_acquire) == 1u &&
               atomic_load_explicit(&m->storage->refs, memory_order_acquire) == 1u);
  int cow_v = (!vc && v->is_contiguous && v->offset == 0 &&
               atomic_load_explicit(&v->refs, memory_order_acquire) == 1u &&
               atomic_load_explicit(&v->storage->refs, memory_order_acquire) == 1u);

  JytTensor *p_out = cow_p ? (jyt_tensor_retain(p), p) : jyt_tensor_alloc_new_with_storage(p->ndim, p->shape, p->dtype, out_dev, storage_dev, 0);
  JytTensor *m_out = cow_m ? (jyt_tensor_retain(m), m) : jyt_tensor_alloc_new_with_storage(m->ndim, m->shape, m->dtype, out_dev, storage_dev, 0);
  JytTensor *v_out = cow_v ? (jyt_tensor_retain(v), v) : jyt_tensor_alloc_new_with_storage(v->ndim, v->shape, v->dtype, out_dev, storage_dev, 0);
  if (!p_out || !m_out || !v_out) {
    jyt_tensor_release(pc); jyt_tensor_release(gc); jyt_tensor_release(mc); jyt_tensor_release(vc);
    jyt_tensor_release(p_out); jyt_tensor_release(m_out); jyt_tensor_release(v_out);
    return jyt_llvm_box_value(jyt_nil());
  }

  int ran_gpu = 0;
#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && jyt_metal_shaders_ensure() && jyt_tb.pso_adamw_f32) {
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    size_t op = 0, og = 0, om = 0, ov = 0, opo = 0, omo = 0, ovo = 0;
    void *bp = jyt_metal_tensor_buffer(up, &rlist, &op);
    void *bg = jyt_metal_tensor_buffer(ug, &rlist, &og);
    void *bm = jyt_metal_tensor_buffer(um, &rlist, &om);
    void *bv = jyt_metal_tensor_buffer(uv, &rlist, &ov);
    void *bpo = jyt_metal_tensor_buffer(p_out, &rlist, &opo);
    void *bmo = jyt_metal_tensor_buffer(m_out, &rlist, &omo);
    void *bvo = jyt_metal_tensor_buffer(v_out, &rlist, &ovo);
    if (bp && bg && bm && bv && bpo && bmo && bvo) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
      void *bufs[7] = { bp, bg, bm, bv, bpo, bmo, bvo };
      size_t offs[7] = { op, og, om, ov, opo, omo, ovo };
      JytMtlAdamWParams ap = {
        (uint64_t)p->numel, (float)lr, (float)beta1, (float)beta2, (float)eps,
        (float)weight_decay, (float)inv_bc1, (float)inv_bc2, 0u
      };
      jyt_metal_encode_1d_dispatch(cb, jyt_tb.pso_adamw_f32, p->numel, bufs, offs, 7u, &ap, sizeof(ap), 7u);
      if (jyt_metal_commit_and_wait(cb)) {
        if (!p_out->storage->is_metal_shared) memcpy(p_out->storage->data, ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bpo, jyt_tb.sel_contents), p_out->storage->byte_len);
        if (!m_out->storage->is_metal_shared) memcpy(m_out->storage->data, ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bmo, jyt_tb.sel_contents), m_out->storage->byte_len);
        if (!v_out->storage->is_metal_shared) memcpy(v_out->storage->data, ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bvo, jyt_tb.sel_contents), v_out->storage->byte_len);
        ran_gpu = 1;
        jyt_tensor_record_dispatch(p->dtype, dev, "metal_adamw", reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (!ran_gpu && dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(pc); jyt_tensor_release(gc); jyt_tensor_release(mc); jyt_tensor_release(vc);
      jyt_tensor_release(p_out); jyt_tensor_release(m_out); jyt_tensor_release(v_out);
      jyt_runtime_error("tensor.adamw_step: Metal GPU execution failed on explicit Device.gpu()");
      return jyt_llvm_box_value(jyt_nil());
    }
    if (!ran_gpu) reason = "gpu_kernel_failed";
  }
#endif

  if (!ran_gpu) {
    double decay_factor = 1.0 - lr * weight_decay;
    double omb1 = 1.0 - beta1;
    double omb2 = 1.0 - beta2;
    for (size_t i = 0; i < p->numel; i++) {
      double pv = jyt_tensor_read_elem_f64(up, up->offset + i);
      double gv = jyt_tensor_read_elem_f64(ug, ug->offset + i);
      double mv = jyt_tensor_read_elem_f64(um, um->offset + i);
      double vv = jyt_tensor_read_elem_f64(uv, uv->offset + i);
      double mn = beta1 * mv + omb1 * gv;
      double vn = beta2 * vv + omb2 * gv * gv;
      double m_hat = mn * inv_bc1;
      double v_hat = vn * inv_bc2;
      double pn = pv * decay_factor - lr * m_hat / (sqrt(v_hat) + eps);
      jyt_tensor_write_elem_f64(p_out, i, pn);
      jyt_tensor_write_elem_f64(m_out, i, mn);
      jyt_tensor_write_elem_f64(v_out, i, vn);
    }
    jyt_tensor_record_dispatch(p->dtype, dev, (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused_adamw", reason, reason);
  }

  jyt_tensor_release(pc); jyt_tensor_release(gc); jyt_tensor_release(mc); jyt_tensor_release(vc);
  if (!jyt_tensor_check_finite_buffer(p_out) || !jyt_tensor_check_finite_buffer(m_out) || !jyt_tensor_check_finite_buffer(v_out)) {
    jyt_tensor_release(p_out); jyt_tensor_release(m_out); jyt_tensor_release(v_out);
    return jyt_llvm_box_value(jyt_nil());
  }

  JytJsonObject *res = jyt_json_object_new();
  jyt_json_object_set_take(res, "param", jyt_tensor_value_take(p_out));
  jyt_json_object_set_take(res, "m", jyt_tensor_value_take(m_out));
  jyt_json_object_set_take(res, "v", jyt_tensor_value_take(v_out));
  return jyt_llvm_box_value(jyt_json_value_take(res));
}

/* ----------------------------------------------------------------------------
 * 3. INT8 & INT4 Per-Group Quantization + On-The-Fly Dequant Quantized GEMM
 * ---------------------------------------------------------------------------- */

static JytTensor *jyt_tensor_quantize_core(const JytTensor *src, uint8_t qdtype, int64_t group_size_in) {
  jyt_tensor_backends_ensure();
  if (src->ndim == 0 || !jyt_tensor_is_float_dtype(src->dtype)) {
    jyt_runtime_error("tensor.quantize expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  size_t cols = (size_t)src->shape[src->ndim - 1];
  size_t rows = (cols > 0) ? (src->numel / cols) : 0u;
  if (group_size_in <= 0) group_size_in = 32;
  uint32_t gs = (uint32_t)group_size_in;
  if (cols > 0 && (size_t)gs > cols) gs = (uint32_t)cols;
  size_t num_groups = (cols > 0) ? ((cols + gs - 1u) / gs) : 0u;
  size_t total_scales = rows * num_groups;

  JytTensor *q = jyt_tensor_alloc_new(src->ndim, src->shape, qdtype, src->device_pref, 1);
  if (!q) return NULL;
  if (!jyt_tensor_storage_alloc_qscales(q->storage, total_scales, gs, src->device_pref)) {
    jyt_tensor_release(q);
    return NULL;
  }
  if (src->numel == 0) return q;

  JytTensor *sc = src->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(src, src->dtype, src->device_pref);
  const JytTensor *us = sc ? sc : src;
  double qmax = (qdtype == JYT_TENSOR_QINT8) ? 127.0 : 7.0;

  for (size_t r = 0; r < rows; r++) {
    for (size_t g = 0; g < num_groups; g++) {
      size_t c0 = g * (size_t)gs;
      size_t c1 = c0 + (size_t)gs;
      if (c1 > cols) c1 = cols;
      double amax = 0.0;
      for (size_t c = c0; c < c1; c++) {
        double v = fabs(jyt_tensor_read_elem_f64(us, us->offset + r * cols + c));
        if (v > amax) amax = v;
      }
      float scale_f = (amax > 0.0) ? (float)(amax / qmax) : 1.0f;
      uint16_t scale_h = jyt_f32_to_f16(scale_f);
      float eff_scale = jyt_f16_to_f32(scale_h);
      if (eff_scale <= 0.0f) { scale_h = jyt_f32_to_f16(1.0f); eff_scale = 1.0f; }
      q->storage->q_scales[r * num_groups + g] = scale_h;
      double inv_scale = 1.0 / (double)eff_scale;

      if (qdtype == JYT_TENSOR_QINT8) {
        int8_t *dst = (int8_t *)q->storage->data;
        for (size_t c = c0; c < c1; c++) {
          double v = jyt_tensor_read_elem_f64(us, us->offset + r * cols + c);
          long qi = lrint(v * inv_scale);
          if (qi < -127) qi = -127;
          if (qi > 127) qi = 127;
          dst[r * cols + c] = (int8_t)qi;
        }
      } else {
        uint8_t *dst = (uint8_t *)q->storage->data;
        for (size_t c = c0; c < c1; c++) {
          double v = jyt_tensor_read_elem_f64(us, us->offset + r * cols + c);
          long qi = lrint(v * inv_scale);
          if (qi < -7) qi = -7;
          if (qi > 7) qi = 7;
          uint8_t nib = (uint8_t)((qi + 8) & 0x0F);
          size_t flat = r * cols + c;
          if ((flat & 1u) == 0u) dst[flat >> 1u] = (uint8_t)((dst[flat >> 1u] & 0xF0u) | nib);
          else dst[flat >> 1u] = (uint8_t)((dst[flat >> 1u] & 0x0Fu) | (uint8_t)(nib << 4u));
        }
      }
    }
  }
  jyt_tensor_release(sc);
  return q;
}

JytValue *jyt_llvm_tensor_quantize_int8_value(JytValue *t_v, int64_t group_size) {
  JytTensor *t = jyt_tensor_require(t_v, "quantize_int8");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_quantize_core(t, JYT_TENSOR_QINT8, group_size)));
}

JytValue *jyt_llvm_tensor_quantize_int4_value(JytValue *t_v, int64_t group_size) {
  JytTensor *t = jyt_tensor_require(t_v, "quantize_int4");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_quantize_core(t, JYT_TENSOR_QINT4, group_size)));
}

JytValue *jyt_llvm_tensor_dequantize_value(JytValue *q_v) {
  jyt_tensor_backends_ensure();
  JytTensor *q = jyt_tensor_require(q_v, "dequantize");
  if (!q) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_is_quant_dtype(q->dtype)) {
    jyt_runtime_error("tensor.dequantize expects a qint8 or qint4 tensor");
    return jyt_llvm_box_value(jyt_nil());
  }
  int q_res = (q->offset == 0 && q->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ELEMENTWISE;
  work.op_name = "tensor.dequantize";
  work.dtype = q->dtype;
  work.gpu_dtype_ok = jyt_hw_prof.is_metal ? 1 : 0;
  work.gpu_param_ok = 1;
  work.io_bytes = (double)q->numel * 5.0;
  work.non_resident_bytes = q_res ? 0.0 : (double)q->storage->byte_len;
  work.peak_buf_bytes = (double)q->numel * 4.0;
  work.numel = q->numel;
  work.all_resident = q_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, q->device_pref);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  JytTensor *out = jyt_tensor_alloc_new_with_storage(q->ndim, q->shape, JYT_TENSOR_F32, out_dev, storage_dev, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  if (q->numel == 0) {
    jyt_tensor_record_dispatch(q->dtype, dev, "empty", "empty_input", "empty_input");
    return jyt_llvm_box_value(jyt_tensor_value_take(out));
  }

  size_t cols = (size_t)q->shape[q->ndim - 1];
  size_t rows = (cols > 0) ? (q->numel / cols) : 0u;
  uint32_t gs = q->storage->q_group_size ? q->storage->q_group_size : 32u;
  size_t num_groups = (cols + gs - 1u) / gs;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available && jyt_metal_shaders_ensure()) {
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    size_t oq = 0, oo = 0;
    void *bq = jyt_metal_tensor_buffer(q, &rlist, &oq);
    void *bs = jyt_metal_qscales_buffer(q, &rlist);
    void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (q->dtype == JYT_TENSOR_QINT8) ? jyt_tb.pso_dequant_qint8_f32 : jyt_tb.pso_dequant_qint4_f32;
    int ran = 0;
    if (bq && bs && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
      void *bufs[3] = { bq, bs, bo };
      size_t offs[3] = { oq, 0u, oo };
      JytMtlDequantParams dp = { (uint64_t)rows, (uint64_t)cols, (uint64_t)num_groups, gs, 0u };
      jyt_metal_encode_1d_dispatch(cb, pso, q->numel, bufs, offs, 3u, &dp, sizeof(dp), 3u);
      if (jyt_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        jyt_tensor_record_dispatch(q->dtype, dev, (q->dtype == JYT_TENSOR_QINT8) ? "metal_dequant_qint8" : "metal_dequant_qint4", reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) return jyt_llvm_box_value(jyt_tensor_value_take(out));
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(out);
      jyt_runtime_error("tensor.dequantize: Metal GPU execution failed on explicit Device.gpu()");
      return jyt_llvm_box_value(jyt_nil());
    }
    reason = "gpu_kernel_failed";
  }
#endif

  float *dst = (float *)out->storage->data;
  const uint16_t *scales = q->storage->q_scales;
  if (q->dtype == JYT_TENSOR_QINT8) {
    const int8_t *src = (const int8_t *)q->storage->data;
    for (size_t r = 0; r < rows; r++) {
      for (size_t c = 0; c < cols; c++) {
        float sc = jyt_f16_to_f32(scales[r * num_groups + c / gs]);
        dst[r * cols + c] = (float)src[r * cols + c] * sc;
      }
    }
  } else {
    const uint8_t *src = (const uint8_t *)q->storage->data;
    for (size_t r = 0; r < rows; r++) {
      for (size_t c = 0; c < cols; c++) {
        size_t flat = r * cols + c;
        uint8_t packed = src[flat >> 1u];
        int nib = ((flat & 1u) == 0u) ? (int)(packed & 0x0Fu) : (int)(packed >> 4u);
        float sc = jyt_f16_to_f32(scales[r * num_groups + c / gs]);
        dst[flat] = (float)(nib - 8) * sc;
      }
    }
  }
  jyt_tensor_record_dispatch(q->dtype, dev, "cpu_dequant", reason, reason);
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

/* Fused on-the-fly dequantizing quantized GEMM/GEMV: X[M,K] (or [B,M,K]) @ Q_weight[K,N] -> Y[M,N] (f32). */
JytValue *jyt_llvm_tensor_matmul_quantized_value(JytValue *x_v, JytValue *qw_v) {
  jyt_tensor_backends_ensure();
  JytTensor *x = jyt_tensor_require(x_v, "matmul_quantized");
  JytTensor *qw = jyt_tensor_require(qw_v, "matmul_quantized");
  if (!x || !qw) return jyt_llvm_box_value(jyt_nil());
  if ((x->ndim != 2 && x->ndim != 3) || qw->ndim != 2 ||
      !jyt_tensor_is_float_dtype(x->dtype) || !jyt_tensor_is_quant_dtype(qw->dtype)) {
    jyt_runtime_error("tensor.matmul_quantized expects float X ([M,K] or [B,M,K]) and 2D qint8/qint4 weight [K,N]");
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t batch = (x->ndim == 3) ? (size_t)x->shape[0] : 1u;
  size_t M = (size_t)x->shape[x->ndim - 2];
  size_t K = (size_t)x->shape[x->ndim - 1];
  size_t K2 = (size_t)qw->shape[0];
  size_t N = (size_t)qw->shape[1];
  if (K != K2) {
    jyt_runtime_error("tensor.matmul_quantized inner dimension mismatch");
    return jyt_llvm_box_value(jyt_nil());
  }

  uint8_t req_dev = x->device_pref;
  if (qw->device_pref == JYT_TENSOR_DEV_GPU) req_dev = JYT_TENSOR_DEV_GPU;
  else if (req_dev == JYT_TENSOR_DEV_AUTO && qw->device_pref != JYT_TENSOR_DEV_AUTO) req_dev = qw->device_pref;

  size_t flops = 2u * batch * M * N * K;
  double x_b = (double)(batch * M * K) * 4.0;
  double w_b = (double)qw->storage->byte_len;
  int x_res = (x->dtype == JYT_TENSOR_F32 && x->is_contiguous && x->offset == 0 && x->storage->is_metal_shared);
  int w_res = (qw->offset == 0 && qw->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_MATMUL_QUANT;
  work.op_name = "tensor.matmul_quantized";
  work.dtype = qw->dtype;
  work.gpu_dtype_ok = jyt_hw_prof.is_metal ? 1 : 0;
  work.gpu_param_ok = 1;
  work.flops = (double)flops;
  work.io_bytes = x_b + w_b + (double)(batch * M * N) * 4.0;
  work.non_resident_bytes = (x_res ? 0.0 : x_b) + (w_res ? 0.0 : w_b);
  work.peak_buf_bytes = x_b > w_b ? x_b : w_b;
  work.all_resident = (x_res && w_res);
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, req_dev);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? JYT_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  int64_t out_shape[3];
  if (x->ndim == 2) { out_shape[0] = (int64_t)M; out_shape[1] = (int64_t)N; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)M; out_shape[2] = (int64_t)N; }

  JytTensor *out = jyt_tensor_alloc_new_with_storage(x->ndim, out_shape, JYT_TENSOR_F32, out_dev, storage_dev, (M == 0 || N == 0 || K == 0));
  if (!out) return jyt_llvm_box_value(jyt_nil());
  if (batch == 0 || M == 0 || N == 0 || K == 0) {
    jyt_tensor_record_dispatch(qw->dtype, dev, "empty", "empty_input", "empty_input");
    return jyt_llvm_box_value(jyt_tensor_value_take(out));
  }

  JytTensor *xf = (x->dtype == JYT_TENSOR_F32 && x->is_contiguous) ? NULL : jyt_tensor_make_contiguous_copy(x, JYT_TENSOR_F32, storage_dev);
  const JytTensor *ux = xf ? xf : x;
  uint32_t gs = qw->storage->q_group_size ? qw->storage->q_group_size : 32u;
  size_t num_groups = (N + gs - 1u) / gs;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available) {
    int ran_gpu = 0;
    if (jyt_metal_shaders_ensure()) {
      void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
      JytMtlReleaseList rlist = {NULL, 0, 0};
      size_t ox = 0, ow = 0, oo = 0;
      void *bx = jyt_metal_tensor_buffer(ux, &rlist, &ox);
      void *bw = jyt_metal_tensor_buffer(qw, &rlist, &ow);
      void *bs = jyt_metal_qscales_buffer(qw, &rlist);
      void *bo = jyt_metal_tensor_buffer(out, &rlist, &oo);
      void *pso = (qw->dtype == JYT_TENSOR_QINT8) ? jyt_tb.pso_matmul_qint8_f32 : jyt_tb.pso_matmul_qint4_f32;
      if (bx && bw && bs && bo && pso) {
        typedef void *(*ObjNoArgFn)(void *, void *);
        void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
        void *bufs[4] = { bx, bw, bs, bo };
        size_t offs[4] = { ox, ow, 0u, oo };
        JytMtlQuantGemmParams qp = { (uint32_t)batch, (uint32_t)M, (uint32_t)N, (uint32_t)K, gs, (uint32_t)num_groups };
        JytMtlSize grid_tg = { (N + 15u) / 16u, (M + 15u) / 16u, batch };
        JytMtlSize tg_sz = { 16u, 16u, 1u };
        jyt_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 4u, &qp, sizeof(qp), 4u);
        if (jyt_metal_commit_and_wait(cb)) {
          if (!out->storage->is_metal_shared) {
            const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bo, jyt_tb.sel_contents);
            memcpy(out->storage->data, src, out->storage->byte_len);
          }
          ran_gpu = 1;
          jyt_tensor_record_dispatch(qw->dtype, dev, (qw->dtype == JYT_TENSOR_QINT8) ? "metal_matmul_qint8" : "metal_matmul_qint4", reason, "");
        }
      }
      jyt_mtl_release_list_drain(&rlist);
      if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    }
    if (ran_gpu) {
      jyt_tensor_release(xf);
      jyt_tensor_cooperative_yield(flops);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
      return jyt_llvm_box_value(jyt_tensor_value_take(out));
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(xf); jyt_tensor_release(out);
      jyt_runtime_error("tensor.matmul_quantized: Metal GPU execution failed on explicit Device.gpu()");
      return jyt_llvm_box_value(jyt_nil());
    }
    reason = "gpu_kernel_failed";
  }
#endif

  /* Fused on-the-fly dequantizing CPU ikj GEMM (zero full-matrix dequant allocation!). */
  const float *px = (const float *)ux->storage->data + ux->offset;
  float *py = (float *)out->storage->data;
  const uint16_t *scales = qw->storage->q_scales;
  float *w_row_buf = (float *)jyt_xmalloc(N * sizeof(float));
  memset(py, 0, out->numel * sizeof(float));
  for (size_t k = 0; k < K; k++) {
    /* Dequantize only ONE row (N floats) into L1 cache and reuse across all B*M rows! */
    const uint16_t *srow = scales + k * num_groups;
    if (qw->dtype == JYT_TENSOR_QINT8) {
      const int8_t *wrow = (const int8_t *)qw->storage->data + k * N;
      for (size_t g = 0; g < num_groups; g++) {
        float sc = jyt_f16_to_f32(srow[g]);
        size_t j0 = g * (size_t)gs;
        size_t j1 = j0 + (size_t)gs;
        if (j1 > N) j1 = N;
        for (size_t j = j0; j < j1; j++) w_row_buf[j] = (float)wrow[j] * sc;
      }
    } else {
      const uint8_t *wq = (const uint8_t *)qw->storage->data;
      for (size_t g = 0; g < num_groups; g++) {
        float sc = jyt_f16_to_f32(srow[g]);
        size_t j0 = g * (size_t)gs;
        size_t j1 = j0 + (size_t)gs;
        if (j1 > N) j1 = N;
        for (size_t j = j0; j < j1; j++) {
          size_t flat = k * N + j;
          uint8_t packed = wq[flat >> 1u];
          int nib = ((flat & 1u) == 0u) ? (int)(packed & 0x0Fu) : (int)(packed >> 4u);
          w_row_buf[j] = (float)(nib - 8) * sc;
        }
      }
    }
    for (size_t bm = 0; bm < batch * M; bm++) {
      float xval = px[bm * K + k];
      float *yrow = py + bm * N;
      for (size_t j = 0; j < N; j++) yrow[j] += xval * w_row_buf[j];
    }
  }
  free(w_row_buf);
  jyt_tensor_record_dispatch(qw->dtype, dev, (qw->dtype == JYT_TENSOR_QINT8) ? "cpu_matmul_qint8" : "cpu_matmul_qint4", reason, reason);
  jyt_tensor_release(xf);
  jyt_tensor_cooperative_yield(flops);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

