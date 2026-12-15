// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Phase 2: Fused Transformer / LLM Primitives, Quantization (INT8/INT4),
 * and Lazy Graph Capture / Single-Command-Buffer Metal 4 Fusion
 * ============================================================================ */

#if defined(__APPLE__)
typedef struct HeyMtlBinopParams { uint64_t n; uint64_t b_mod; uint32_t op; uint32_t _pad; } HeyMtlBinopParams;
typedef struct HeyMtlScaleParams { uint64_t n; float scalar; uint32_t _pad; } HeyMtlScaleParams;
typedef struct HeyMtlNormParams { uint64_t rows; uint64_t cols; float eps; uint32_t flags; } HeyMtlNormParams;
typedef struct HeyMtlAdamWParams {
  uint64_t n; float lr; float beta1; float beta2; float eps; float weight_decay; float inv_bc1; float inv_bc2; uint32_t _pad;
} HeyMtlAdamWParams;
typedef struct HeyMtlFlashAttnParams {
  uint32_t B; uint32_t Tq; uint32_t Tk; uint32_t D; uint32_t Dv; float scale; uint32_t causal;
} HeyMtlFlashAttnParams;
typedef struct HeyMtlQuantGemmParams {
  uint32_t B; uint32_t M; uint32_t N; uint32_t K; uint32_t group_size; uint32_t num_groups;
} HeyMtlQuantGemmParams;
typedef struct HeyMtlDequantParams {
  uint64_t rows; uint64_t cols; uint64_t num_groups; uint32_t group_size; uint32_t _pad;
} HeyMtlDequantParams;

static int hey_metal_commit_and_wait(void *cb) {
  typedef void (*VoidNoArgFn)(void *, void *);
  typedef void *(*ObjNoArgFn)(void *, void *);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_commit);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_waitUntilCompleted);
  return ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_error) == NULL;
}
#endif

/* ----------------------------------------------------------------------------
 * 1. FlashAttention-2: O(T) Tiled Online-Softmax Attention (CPU + Metal 4 GPU)
 * ---------------------------------------------------------------------------- */

static HeyTensor *hey_tensor_flash_attention_core(const HeyTensor *q, const HeyTensor *k, const HeyTensor *v, int causal) {
  hey_tensor_backends_ensure();
  if ((q->ndim != 2 && q->ndim != 3) || q->ndim != k->ndim || q->ndim != v->ndim ||
      q->dtype != k->dtype || q->dtype != v->dtype || !hey_tensor_is_float_dtype(q->dtype)) {
    hey_runtime_error("tensor.flash_attention expects matching 2D [T,D] or 3D [B,T,D] float tensors");
    return NULL;
  }
  size_t batch = (q->ndim == 3) ? (size_t)q->shape[0] : 1u;
  size_t Tq = (size_t)q->shape[q->ndim - 2];
  size_t D = (size_t)q->shape[q->ndim - 1];
  size_t Tk = (size_t)k->shape[k->ndim - 2];
  size_t Dv = (size_t)v->shape[v->ndim - 1];
  if ((size_t)k->shape[k->ndim - 1] != D || (size_t)v->shape[v->ndim - 2] != Tk ||
      (q->ndim == 3 && (k->shape[0] != q->shape[0] || v->shape[0] != q->shape[0]))) {
    hey_runtime_error("tensor.flash_attention dimension mismatch");
    return NULL;
  }

  uint8_t req_dev = q->device_pref;
  if (k->device_pref == HEY_TENSOR_DEV_GPU || v->device_pref == HEY_TENSOR_DEV_GPU) req_dev = HEY_TENSOR_DEV_GPU;
  else if (req_dev == HEY_TENSOR_DEV_AUTO && k->device_pref != HEY_TENSOR_DEV_AUTO) req_dev = k->device_pref;
  else if (req_dev == HEY_TENSOR_DEV_AUTO && v->device_pref != HEY_TENSOR_DEV_AUTO) req_dev = v->device_pref;
  int64_t out_shape[3];
  if (q->ndim == 2) { out_shape[0] = (int64_t)Tq; out_shape[1] = (int64_t)Dv; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)Tq; out_shape[2] = (int64_t)Dv; }

  size_t work_ops = 2u * batch * Tq * Tk * (D + Dv);
  size_t es = hey_tensor_dtype_size(q->dtype);
  double q_b = (double)q->numel * (double)es, k_b = (double)k->numel * (double)es, v_b = (double)v->numel * (double)es;
  int q_res = (q->is_contiguous && q->offset == 0 && q->storage->is_metal_shared);
  int k_res = (k->is_contiguous && k->offset == 0 && k->storage->is_metal_shared);
  int v_res = (v->is_contiguous && v->offset == 0 && v->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_FLASH_ATTN;
  work.op_name = "tensor.flash_attention";
  work.dtype = q->dtype;
  work.gpu_dtype_ok = (hey_hw_prof.is_metal && (q->dtype == HEY_TENSOR_F32 || q->dtype == HEY_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.flops = (double)work_ops;
  work.io_bytes = q_b + k_b + v_b;
  work.non_resident_bytes = (q_res ? 0.0 : q_b) + (k_res ? 0.0 : k_b) + (v_res ? 0.0 : v_b);
  work.peak_buf_bytes = q_b > k_b ? (q_b > v_b ? q_b : v_b) : (k_b > v_b ? k_b : v_b);
  work.all_resident = (q_res && k_res && v_res);
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *out = hey_tensor_alloc_new_with_storage(q->ndim, out_shape, q->dtype, out_dev, storage_dev, (Tq == 0 || Tk == 0 || Dv == 0));
  if (!out) return NULL;
  if (batch == 0 || Tq == 0 || Tk == 0 || D == 0 || Dv == 0) {
    hey_tensor_record_dispatch(q->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }

  HeyTensor *qc = q->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(q, q->dtype, storage_dev);
  HeyTensor *kc = k->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(k, k->dtype, storage_dev);
  HeyTensor *vc = v->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(v, v->dtype, storage_dev);
  const HeyTensor *uq = qc ? qc : q;
  const HeyTensor *uk = kc ? kc : k;
  const HeyTensor *uv = vc ? vc : v;
  double scale = 1.0 / sqrt((double)D);

#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available) {
    int ran_gpu = 0;
    if (hey_metal_shaders_ensure()) {
      void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
      HeyMtlReleaseList rlist = {NULL, 0, 0};
      size_t oq = 0, ok_b = 0, ov = 0, oo = 0;
      void *bq = hey_metal_tensor_buffer(uq, &rlist, &oq);
      void *bk = hey_metal_tensor_buffer(uk, &rlist, &ok_b);
      void *bv = hey_metal_tensor_buffer(uv, &rlist, &ov);
      void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
      void *pso = (q->dtype == HEY_TENSOR_F16) ? hey_tb.pso_flash_attn_f16 : hey_tb.pso_flash_attn_f32;
      if (bq && bk && bv && bo && pso) {
        typedef void *(*ObjNoArgFn)(void *, void *);
        void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
        void *bufs[4] = { bq, bk, bv, bo };
        size_t offs[4] = { oq, ok_b, ov, oo };
        HeyMtlFlashAttnParams params = {
          (uint32_t)batch, (uint32_t)Tq, (uint32_t)Tk, (uint32_t)D, (uint32_t)Dv,
          (float)scale, (uint32_t)(causal ? 1u : 0u)
        };
        HeyMtlSize grid_tg = { Tq, batch, 1u };
        HeyMtlSize tg_sz = { 64u, 1u, 1u };
        hey_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 4u, &params, sizeof(params), 4u);
        if (hey_metal_commit_and_wait(cb)) {
          if (!out->storage->is_metal_shared) {
            const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
            memcpy(out->storage->data, src, out->storage->byte_len);
          }
          ran_gpu = 1;
          hey_tensor_record_dispatch(q->dtype, dev, (q->dtype == HEY_TENSOR_F16) ? "metal_flash_attn_f16" : "metal_flash_attn", reason, "");
        }
      }
      hey_mtl_release_list_drain(&rlist);
      if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    }
    if (ran_gpu) goto done;
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(qc); hey_tensor_release(kc); hey_tensor_release(vc); hey_tensor_release(out);
      hey_runtime_error("tensor.flash_attention: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  /* CPU Tiled Online-Softmax FlashAttention-2: O(Bc + Dv) scratch memory (ZERO O(T^2) allocation!). */
  const size_t BC = 64u;
  double tile_scores[64];
  double *acc = (double *)hey_xmalloc(Dv * sizeof(double));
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
          if (q->dtype == HEY_TENSOR_F64) {
            const double *qp = (const double *)uq->storage->data + q_base;
            const double *kp = (const double *)uk->storage->data + k_base;
            for (size_t d = 0; d < D; d++) dot += qp[d] * kp[d];
          } else if (q->dtype == HEY_TENSOR_F32) {
            const float *qp = (const float *)uq->storage->data + q_base;
            const float *kp = (const float *)uk->storage->data + k_base;
            for (size_t d = 0; d < D; d++) dot += (double)qp[d] * (double)kp[d];
          } else {
            for (size_t d = 0; d < D; d++) {
              dot += hey_tensor_read_elem_f64(uq, q_base + d) * hey_tensor_read_elem_f64(uk, k_base + d);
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
          if (q->dtype == HEY_TENSOR_F64) {
            const double *vp = (const double *)uv->storage->data + v_base;
            for (size_t d = 0; d < Dv; d++) acc[d] += p * vp[d];
          } else if (q->dtype == HEY_TENSOR_F32) {
            const float *vp = (const float *)uv->storage->data + v_base;
            for (size_t d = 0; d < Dv; d++) acc[d] += p * (double)vp[d];
          } else {
            for (size_t d = 0; d < Dv; d++) acc[d] += p * hey_tensor_read_elem_f64(uv, v_base + d);
          }
        }
        l_i = l_i * alpha + l_ij;
        m_i = m_new;
      }
      double inv_l = (l_i > 0.0) ? (1.0 / l_i) : 0.0;
      size_t o_base = (b * Tq + i) * Dv;
      for (size_t d = 0; d < Dv; d++) hey_tensor_write_elem_f64(out, o_base + d, acc[d] * inv_l);
    }
  }
  free(acc);
  hey_tensor_record_dispatch(q->dtype, dev, (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar_flash_attn" : "cpu_tiled_flash_attn", reason, reason);

#if defined(__APPLE__)
done:
#endif
  hey_tensor_release(qc);
  hey_tensor_release(kc);
  hey_tensor_release(vc);
  hey_tensor_cooperative_yield(work_ops);
  if (!hey_tensor_check_finite_buffer(out)) {
    hey_tensor_release(out);
    return NULL;
  }
  return out;
}

HeyValue *hey_llvm_tensor_flash_attention_value(HeyValue *q_v, HeyValue *k_v, HeyValue *v_v, int64_t causal) {
  HeyTensor *q = hey_tensor_require(q_v, "flash_attention");
  HeyTensor *k = hey_tensor_require(k_v, "flash_attention");
  HeyTensor *v = hey_tensor_require(v_v, "flash_attention");
  if (!q || !k || !v) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_flash_attention_core(q, k, v, causal != 0)));
}

/* ----------------------------------------------------------------------------
 * 2. Fused RMSNorm, LayerNorm+Residual, SiLU, SwiGLU, and AdamW
 * ---------------------------------------------------------------------------- */

static HeyTensor *hey_tensor_rms_norm_core_dev(const HeyTensor *x, const HeyTensor *w, double eps, uint8_t force_dev_override) {
  hey_tensor_backends_ensure();
  if (x->ndim == 0 || !hey_tensor_is_float_dtype(x->dtype)) {
    hey_runtime_error("tensor.rms_norm expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  size_t cols = (size_t)x->shape[x->ndim - 1];
  size_t rows = (cols > 0) ? (x->numel / cols) : 0u;
  if (w && (w->ndim != 1 || (size_t)w->shape[0] != cols || w->dtype != x->dtype)) {
    hey_runtime_error("tensor.rms_norm: weight must be 1D [D] matching x dtype and last dimension");
    return NULL;
  }
  uint8_t req_dev = (force_dev_override != HEY_TENSOR_DEV_AUTO) ? force_dev_override : x->device_pref;
  size_t es = hey_tensor_dtype_size(x->dtype);
  int x_res = (x->is_contiguous && x->offset == 0 && x->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_ELEMENTWISE;
  work.op_name = "tensor.rms_norm";
  work.dtype = x->dtype;
  work.gpu_dtype_ok = (hey_hw_prof.is_metal && (x->dtype == HEY_TENSOR_F32 || x->dtype == HEY_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 2.0 * (double)x->numel * (double)es;
  work.non_resident_bytes = x_res ? 0.0 : (double)x->numel * (double)es;
  work.peak_buf_bytes = (double)x->numel * (double)es;
  work.numel = x->numel;
  work.all_resident = x_res;
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *out = hey_tensor_alloc_new_with_storage(x->ndim, x->shape, x->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (x->numel == 0) {
    hey_tensor_record_dispatch(x->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  HeyTensor *xc = x->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(x, x->dtype, storage_dev);
  HeyTensor *wc = (w && !w->is_contiguous) ? hey_tensor_make_contiguous_copy(w, w->dtype, storage_dev) : NULL;
  const HeyTensor *ux = xc ? xc : x;
  const HeyTensor *uw = wc ? wc : w;

#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available && hey_metal_shaders_ensure()) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    size_t ox = 0, ow = 0, oo = 0;
    void *bx = hey_metal_tensor_buffer(ux, &rlist, &ox);
    void *bw = uw ? hey_metal_tensor_buffer(uw, &rlist, &ow) : bx;
    void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (x->dtype == HEY_TENSOR_F16) ? hey_tb.pso_rms_norm_f16 : hey_tb.pso_rms_norm_f32;
    int ran = 0;
    if (bx && bw && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
      void *bufs[3] = { bx, bw, bo };
      size_t offs[3] = { ox, uw ? ow : ox, oo };
      HeyMtlNormParams p = { (uint64_t)rows, (uint64_t)cols, (float)eps, uw ? 1u : 0u };
      HeyMtlSize grid_tg = { rows, 1u, 1u };
      HeyMtlSize tg_sz = { 256u, 1u, 1u };
      hey_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 3u, &p, sizeof(p), 3u);
      if (hey_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        hey_tensor_record_dispatch(x->dtype, dev, (x->dtype == HEY_TENSOR_F16) ? "metal_rms_norm_f16" : "metal_rms_norm", reason, "");
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) {
      hey_tensor_release(xc); hey_tensor_release(wc);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(xc); hey_tensor_release(wc); hey_tensor_release(out);
      hey_runtime_error("tensor.rms_norm: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  for (size_t r = 0; r < rows; r++) {
    double ss = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double v = hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c);
      ss += v * v;
    }
    double inv_rms = 1.0 / sqrt(ss / (double)cols + eps);
    for (size_t c = 0; c < cols; c++) {
      double v = hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) * inv_rms;
      if (uw) v *= hey_tensor_read_elem_f64(uw, uw->offset + c);
      hey_tensor_write_elem_f64(out, r * cols + c, v);
    }
  }
  hey_tensor_record_dispatch(x->dtype, dev, (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  hey_tensor_release(xc);
  hey_tensor_release(wc);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

static HeyTensor *hey_tensor_rms_norm_core(const HeyTensor *x, const HeyTensor *w, double eps) {
  return hey_tensor_rms_norm_core_dev(x, w, eps, HEY_TENSOR_DEV_AUTO);
}

HeyValue *hey_llvm_tensor_rms_norm_value(HeyValue *x_v, HeyValue *w_v, double eps) {
  HeyTensor *x = hey_tensor_require(x_v, "rms_norm");
  if (!x) return hey_llvm_box_value(hey_nil());
  HeyTensor *w = NULL;
  if (w_v && ((uintptr_t)w_v & 1u) == 0u && w_v->kind != HEY_NIL) {
    w = hey_tensor_require(w_v, "rms_norm");
    if (!w) return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_rms_norm_core(x, w, eps)));
}

static HeyTensor *hey_tensor_layer_norm_residual_core(const HeyTensor *x, const HeyTensor *res,
                                                      const HeyTensor *gamma, const HeyTensor *beta, double eps) {
  hey_tensor_backends_ensure();
  if (x->ndim == 0 || !hey_tensor_is_float_dtype(x->dtype) ||
      !hey_tensor_same_shape(x, res) || x->dtype != res->dtype) {
    hey_runtime_error("tensor.layer_norm_residual expects matching floating-point x and residual tensors");
    return NULL;
  }
  size_t cols = (size_t)x->shape[x->ndim - 1];
  size_t rows = (cols > 0) ? (x->numel / cols) : 0u;
  if (gamma && (gamma->ndim != 1 || (size_t)gamma->shape[0] != cols || gamma->dtype != x->dtype)) {
    hey_runtime_error("tensor.layer_norm_residual: gamma must be 1D [D] matching x");
    return NULL;
  }
  if (beta && (beta->ndim != 1 || (size_t)beta->shape[0] != cols || beta->dtype != x->dtype)) {
    hey_runtime_error("tensor.layer_norm_residual: beta must be 1D [D] matching x");
    return NULL;
  }
  uint8_t req_dev = (res->device_pref == HEY_TENSOR_DEV_GPU) ? HEY_TENSOR_DEV_GPU : x->device_pref;
  size_t es = hey_tensor_dtype_size(x->dtype);
  int all_res = (x->is_contiguous && x->offset == 0 && x->storage->is_metal_shared &&
                 res->is_contiguous && res->offset == 0 && res->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_ELEMENTWISE;
  work.op_name = "tensor.layer_norm_residual";
  work.dtype = x->dtype;
  work.gpu_dtype_ok = (hey_hw_prof.is_metal && (x->dtype == HEY_TENSOR_F32 || x->dtype == HEY_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 3.0 * (double)x->numel * (double)es;
  work.non_resident_bytes = all_res ? 0.0 : 2.0 * (double)x->numel * (double)es;
  work.peak_buf_bytes = (double)x->numel * (double)es;
  work.numel = x->numel;
  work.all_resident = all_res;
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *out = hey_tensor_alloc_new_with_storage(x->ndim, x->shape, x->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (x->numel == 0) {
    hey_tensor_record_dispatch(x->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  HeyTensor *xc = x->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(x, x->dtype, storage_dev);
  HeyTensor *rc = res->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(res, res->dtype, storage_dev);
  HeyTensor *gc = (gamma && !gamma->is_contiguous) ? hey_tensor_make_contiguous_copy(gamma, gamma->dtype, storage_dev) : NULL;
  HeyTensor *bc = (beta && !beta->is_contiguous) ? hey_tensor_make_contiguous_copy(beta, beta->dtype, storage_dev) : NULL;
  const HeyTensor *ux = xc ? xc : x;
  const HeyTensor *ur = rc ? rc : res;
  const HeyTensor *ug = gc ? gc : gamma;
  const HeyTensor *ub = bc ? bc : beta;

#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available && hey_metal_shaders_ensure()) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    size_t ox = 0, ores = 0, og = 0, ob = 0, oo = 0;
    void *bx = hey_metal_tensor_buffer(ux, &rlist, &ox);
    void *bres = hey_metal_tensor_buffer(ur, &rlist, &ores);
    void *bg = ug ? hey_metal_tensor_buffer(ug, &rlist, &og) : bx;
    void *bb = ub ? hey_metal_tensor_buffer(ub, &rlist, &ob) : bx;
    void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (x->dtype == HEY_TENSOR_F16) ? hey_tb.pso_layer_norm_res_f16 : hey_tb.pso_layer_norm_res_f32;
    int ran = 0;
    if (bx && bres && bg && bb && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
      void *bufs[5] = { bx, bres, bg, bb, bo };
      size_t offs[5] = { ox, ores, ug ? og : ox, ub ? ob : ox, oo };
      uint32_t flags = (ug ? 1u : 0u) | (ub ? 2u : 0u);
      HeyMtlNormParams p = { (uint64_t)rows, (uint64_t)cols, (float)eps, flags };
      HeyMtlSize grid_tg = { rows, 1u, 1u };
      HeyMtlSize tg_sz = { 256u, 1u, 1u };
      hey_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 5u, &p, sizeof(p), 5u);
      if (hey_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        hey_tensor_record_dispatch(x->dtype, dev, "metal_layer_norm_residual", reason, "");
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) {
      hey_tensor_release(xc); hey_tensor_release(rc); hey_tensor_release(gc); hey_tensor_release(bc);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(xc); hey_tensor_release(rc); hey_tensor_release(gc); hey_tensor_release(bc); hey_tensor_release(out);
      hey_runtime_error("tensor.layer_norm_residual: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  for (size_t r = 0; r < rows; r++) {
    double mean = 0.0;
    for (size_t c = 0; c < cols; c++) {
      mean += hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) +
              hey_tensor_read_elem_f64(ur, ur->offset + r * cols + c);
    }
    mean /= (double)cols;
    double var = 0.0;
    for (size_t c = 0; c < cols; c++) {
      double h = hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) +
                 hey_tensor_read_elem_f64(ur, ur->offset + r * cols + c);
      double d = h - mean;
      var += d * d;
    }
    var /= (double)cols;
    double inv_std = 1.0 / sqrt(var + eps);
    for (size_t c = 0; c < cols; c++) {
      double h = hey_tensor_read_elem_f64(ux, ux->offset + r * cols + c) +
                 hey_tensor_read_elem_f64(ur, ur->offset + r * cols + c);
      double y = (h - mean) * inv_std;
      if (ug) y *= hey_tensor_read_elem_f64(ug, ug->offset + c);
      if (ub) y += hey_tensor_read_elem_f64(ub, ub->offset + c);
      hey_tensor_write_elem_f64(out, r * cols + c, y);
    }
  }
  hey_tensor_record_dispatch(x->dtype, dev, (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  hey_tensor_release(xc); hey_tensor_release(rc); hey_tensor_release(gc); hey_tensor_release(bc);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

HeyValue *hey_llvm_tensor_layer_norm_residual_value(HeyValue *x_v, HeyValue *res_v, HeyValue *gamma_v, HeyValue *beta_v, double eps) {
  HeyTensor *x = hey_tensor_require(x_v, "layer_norm_residual");
  HeyTensor *res = hey_tensor_require(res_v, "layer_norm_residual");
  if (!x || !res) return hey_llvm_box_value(hey_nil());
  HeyTensor *gamma = NULL, *beta = NULL;
  if (gamma_v && ((uintptr_t)gamma_v & 1u) == 0u && gamma_v->kind != HEY_NIL) {
    gamma = hey_tensor_require(gamma_v, "layer_norm_residual");
    if (!gamma) return hey_llvm_box_value(hey_nil());
  }
  if (beta_v && ((uintptr_t)beta_v & 1u) == 0u && beta_v->kind != HEY_NIL) {
    beta = hey_tensor_require(beta_v, "layer_norm_residual");
    if (!beta) return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_layer_norm_residual_core(x, res, gamma, beta, eps)));
}

static HeyTensor *hey_tensor_silu_core_dev(const HeyTensor *a, uint8_t force_dev_override) {
  hey_tensor_backends_ensure();
  if (!hey_tensor_is_float_dtype(a->dtype)) {
    hey_runtime_error("tensor.silu expects a floating-point tensor");
    return NULL;
  }
  uint8_t req_dev = (force_dev_override != HEY_TENSOR_DEV_AUTO) ? force_dev_override : a->device_pref;
  size_t es = hey_tensor_dtype_size(a->dtype);
  int a_res = (a->is_contiguous && a->offset == 0 && a->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_ELEMENTWISE;
  work.op_name = "tensor.silu";
  work.dtype = a->dtype;
  work.gpu_dtype_ok = (hey_hw_prof.is_metal && (a->dtype == HEY_TENSOR_F32 || a->dtype == HEY_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 2.0 * (double)a->numel * (double)es;
  work.non_resident_bytes = a_res ? 0.0 : (double)a->numel * (double)es;
  work.peak_buf_bytes = (double)a->numel * (double)es;
  work.numel = a->numel;
  work.all_resident = a_res;
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *out = hey_tensor_alloc_new_with_storage(a->ndim, a->shape, a->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) {
    hey_tensor_record_dispatch(a->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, storage_dev);
  const HeyTensor *ua = ac ? ac : a;
#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available && hey_metal_shaders_ensure()) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    size_t oa = 0, oo = 0;
    void *ba = hey_metal_tensor_buffer(ua, &rlist, &oa);
    void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (a->dtype == HEY_TENSOR_F16) ? hey_tb.pso_silu_f16 : hey_tb.pso_silu_f32;
    int ran = 0;
    if (ba && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
      void *bufs[2] = { ba, bo };
      size_t offs[2] = { oa, oo };
      uint64_t un = (uint64_t)a->numel;
      hey_metal_encode_1d_dispatch(cb, pso, a->numel, bufs, offs, 2u, &un, sizeof(un), 2u);
      if (hey_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        hey_tensor_record_dispatch(a->dtype, dev, "metal_silu", reason, "");
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) {
      hey_tensor_release(ac);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(ac); hey_tensor_release(out);
      hey_runtime_error("tensor.silu: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif
  for (size_t i = 0; i < a->numel; i++) {
    double x = hey_tensor_read_elem_f64(ua, ua->offset + i);
    hey_tensor_write_elem_f64(out, i, x / (1.0 + exp(-x)));
  }
  hey_tensor_record_dispatch(a->dtype, dev, (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  hey_tensor_release(ac);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

static HeyTensor *hey_tensor_silu_core(const HeyTensor *a) {
  return hey_tensor_silu_core_dev(a, HEY_TENSOR_DEV_AUTO);
}

HeyValue *hey_llvm_tensor_silu_value(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "silu");
  if (!a) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_silu_core(a)));
}

static HeyTensor *hey_tensor_swiglu_core_dev(const HeyTensor *gate, const HeyTensor *up, uint8_t force_dev_override) {
  hey_tensor_backends_ensure();
  if (!hey_tensor_same_shape(gate, up) || gate->dtype != up->dtype || !hey_tensor_is_float_dtype(gate->dtype)) {
    hey_runtime_error("tensor.swiglu expects matching floating-point gate and up tensors");
    return NULL;
  }
  uint8_t req_dev = (up->device_pref == HEY_TENSOR_DEV_GPU) ? HEY_TENSOR_DEV_GPU : gate->device_pref;
  if (force_dev_override != HEY_TENSOR_DEV_AUTO) req_dev = force_dev_override;
  size_t es = hey_tensor_dtype_size(gate->dtype);
  int all_res = (gate->is_contiguous && gate->offset == 0 && gate->storage->is_metal_shared &&
                 up->is_contiguous && up->offset == 0 && up->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_ELEMENTWISE;
  work.op_name = "tensor.swiglu";
  work.dtype = gate->dtype;
  work.gpu_dtype_ok = (hey_hw_prof.is_metal && (gate->dtype == HEY_TENSOR_F32 || gate->dtype == HEY_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.io_bytes = 3.0 * (double)gate->numel * (double)es;
  work.non_resident_bytes = all_res ? 0.0 : 2.0 * (double)gate->numel * (double)es;
  work.peak_buf_bytes = (double)gate->numel * (double)es;
  work.numel = gate->numel;
  work.all_resident = all_res;
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return NULL;
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *out = hey_tensor_alloc_new_with_storage(gate->ndim, gate->shape, gate->dtype, out_dev, storage_dev, 0);
  if (!out) return NULL;
  if (gate->numel == 0) {
    hey_tensor_record_dispatch(gate->dtype, dev, "empty", "empty_input", "empty_input");
    return out;
  }
  HeyTensor *gc = gate->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(gate, gate->dtype, storage_dev);
  HeyTensor *uc = up->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(up, up->dtype, storage_dev);
  const HeyTensor *ug = gc ? gc : gate;
  const HeyTensor *uu = uc ? uc : up;

#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available && hey_metal_shaders_ensure()) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    size_t og = 0, ou = 0, oo = 0;
    void *bg = hey_metal_tensor_buffer(ug, &rlist, &og);
    void *bu = hey_metal_tensor_buffer(uu, &rlist, &ou);
    void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (gate->dtype == HEY_TENSOR_F16) ? hey_tb.pso_swiglu_f16 : hey_tb.pso_swiglu_f32;
    int ran = 0;
    if (bg && bu && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
      void *bufs[3] = { bg, bu, bo };
      size_t offs[3] = { og, ou, oo };
      uint64_t un = (uint64_t)gate->numel;
      hey_metal_encode_1d_dispatch(cb, pso, gate->numel, bufs, offs, 3u, &un, sizeof(un), 3u);
      if (hey_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        hey_tensor_record_dispatch(gate->dtype, dev, (gate->dtype == HEY_TENSOR_F16) ? "metal_swiglu_f16" : "metal_swiglu", reason, "");
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) {
      hey_tensor_release(gc); hey_tensor_release(uc);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
      return out;
    }
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(gc); hey_tensor_release(uc); hey_tensor_release(out);
      hey_runtime_error("tensor.swiglu: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
    reason = "gpu_kernel_failed";
  }
#endif

  if (gate->dtype == HEY_TENSOR_F32) {
    const float *pg = (const float *)ug->storage->data + ug->offset;
    const float *pu = (const float *)uu->storage->data + uu->offset;
    float *po = (float *)out->storage->data;
    for (size_t i = 0; i < gate->numel; i++) {
      float g = pg[i];
      po[i] = (g / (1.0f + expf(-g))) * pu[i];
    }
  } else {
    for (size_t i = 0; i < gate->numel; i++) {
      double g = hey_tensor_read_elem_f64(ug, ug->offset + i);
      double u = hey_tensor_read_elem_f64(uu, uu->offset + i);
      hey_tensor_write_elem_f64(out, i, (g / (1.0 + exp(-g))) * u);
    }
  }
  hey_tensor_record_dispatch(gate->dtype, dev, (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused", reason, reason);
  hey_tensor_release(gc);
  hey_tensor_release(uc);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

static HeyTensor *hey_tensor_swiglu_core(const HeyTensor *gate, const HeyTensor *up) {
  return hey_tensor_swiglu_core_dev(gate, up, HEY_TENSOR_DEV_AUTO);
}

HeyValue *hey_llvm_tensor_swiglu_value(HeyValue *gate_v, HeyValue *up_v) {
  HeyTensor *g = hey_tensor_require(gate_v, "swiglu");
  HeyTensor *u = hey_tensor_require(up_v, "swiglu");
  if (!g || !u) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_swiglu_core(g, u)));
}

/* Fused 1-pass COW-safe AdamW step: returns {param, m, v} with zero intermediate allocations. */
HeyValue *hey_llvm_tensor_adamw_step_value(HeyValue *param_v, HeyValue *grad_v, HeyValue *m_v, HeyValue *v_v,
                                           double lr, double beta1, double beta2, double eps,
                                           double weight_decay, int64_t step) {
  HeyTensor *p = hey_tensor_require(param_v, "adamw_step");
  HeyTensor *g = hey_tensor_require(grad_v, "adamw_step");
  HeyTensor *m = hey_tensor_require(m_v, "adamw_step");
  HeyTensor *v = hey_tensor_require(v_v, "adamw_step");
  if (!p || !g || !m || !v) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_same_shape(p, g) || !hey_tensor_same_shape(p, m) || !hey_tensor_same_shape(p, v) ||
      p->dtype != g->dtype || p->dtype != m->dtype || p->dtype != v->dtype ||
      !hey_tensor_is_float_dtype(p->dtype)) {
    hey_runtime_error("tensor.adamw_step: param/grad/m/v must have matching floating-point shapes and dtypes");
    return hey_llvm_box_value(hey_nil());
  }
  if (step < 1) step = 1;
  if (!isfinite(lr) || !isfinite(beta1) || !isfinite(beta2) || !isfinite(eps) || !isfinite(weight_decay)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor.adamw_step: non-finite hyperparameter");
    return hey_llvm_box_value(hey_nil());
  }

  hey_tensor_backends_ensure();
  double bc1 = 1.0 - pow(beta1, (double)step);
  double bc2 = 1.0 - pow(beta2, (double)step);
  double inv_bc1 = (bc1 > 0.0) ? (1.0 / bc1) : 1.0;
  double inv_bc2 = (bc2 > 0.0) ? (1.0 / bc2) : 1.0;
  uint8_t req_dev = p->device_pref;
  size_t es = hey_tensor_dtype_size(p->dtype);
  int p_res = (p->is_contiguous && p->offset == 0 && p->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_ELEMENTWISE;
  work.op_name = "tensor.adamw_step";
  work.dtype = p->dtype;
  work.gpu_dtype_ok = (hey_hw_prof.is_metal && p->dtype == HEY_TENSOR_F32);
  work.gpu_param_ok = 1;
  work.io_bytes = 7.0 * (double)p->numel * (double)es;
  work.non_resident_bytes = p_res ? 0.0 : 4.0 * (double)p->numel * (double)es;
  work.peak_buf_bytes = (double)p->numel * (double)es;
  work.numel = p->numel;
  work.all_resident = p_res;
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return hey_llvm_box_value(hey_nil());
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *pc = p->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(p, p->dtype, storage_dev);
  HeyTensor *gc = g->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(g, g->dtype, storage_dev);
  HeyTensor *mc = m->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(m, m->dtype, storage_dev);
  HeyTensor *vc = v->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(v, v->dtype, storage_dev);
  const HeyTensor *up = pc ? pc : p;
  const HeyTensor *ug = gc ? gc : g;
  const HeyTensor *um = mc ? mc : m;
  const HeyTensor *uv = vc ? vc : v;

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

  HeyTensor *p_out = cow_p ? (hey_tensor_retain(p), p) : hey_tensor_alloc_new_with_storage(p->ndim, p->shape, p->dtype, out_dev, storage_dev, 0);
  HeyTensor *m_out = cow_m ? (hey_tensor_retain(m), m) : hey_tensor_alloc_new_with_storage(m->ndim, m->shape, m->dtype, out_dev, storage_dev, 0);
  HeyTensor *v_out = cow_v ? (hey_tensor_retain(v), v) : hey_tensor_alloc_new_with_storage(v->ndim, v->shape, v->dtype, out_dev, storage_dev, 0);
  if (!p_out || !m_out || !v_out) {
    hey_tensor_release(pc); hey_tensor_release(gc); hey_tensor_release(mc); hey_tensor_release(vc);
    hey_tensor_release(p_out); hey_tensor_release(m_out); hey_tensor_release(v_out);
    return hey_llvm_box_value(hey_nil());
  }

  int ran_gpu = 0;
#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available && hey_metal_shaders_ensure() && hey_tb.pso_adamw_f32) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    size_t op = 0, og = 0, om = 0, ov = 0, opo = 0, omo = 0, ovo = 0;
    void *bp = hey_metal_tensor_buffer(up, &rlist, &op);
    void *bg = hey_metal_tensor_buffer(ug, &rlist, &og);
    void *bm = hey_metal_tensor_buffer(um, &rlist, &om);
    void *bv = hey_metal_tensor_buffer(uv, &rlist, &ov);
    void *bpo = hey_metal_tensor_buffer(p_out, &rlist, &opo);
    void *bmo = hey_metal_tensor_buffer(m_out, &rlist, &omo);
    void *bvo = hey_metal_tensor_buffer(v_out, &rlist, &ovo);
    if (bp && bg && bm && bv && bpo && bmo && bvo) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
      void *bufs[7] = { bp, bg, bm, bv, bpo, bmo, bvo };
      size_t offs[7] = { op, og, om, ov, opo, omo, ovo };
      HeyMtlAdamWParams ap = {
        (uint64_t)p->numel, (float)lr, (float)beta1, (float)beta2, (float)eps,
        (float)weight_decay, (float)inv_bc1, (float)inv_bc2, 0u
      };
      hey_metal_encode_1d_dispatch(cb, hey_tb.pso_adamw_f32, p->numel, bufs, offs, 7u, &ap, sizeof(ap), 7u);
      if (hey_metal_commit_and_wait(cb)) {
        if (!p_out->storage->is_metal_shared) memcpy(p_out->storage->data, ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bpo, hey_tb.sel_contents), p_out->storage->byte_len);
        if (!m_out->storage->is_metal_shared) memcpy(m_out->storage->data, ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bmo, hey_tb.sel_contents), m_out->storage->byte_len);
        if (!v_out->storage->is_metal_shared) memcpy(v_out->storage->data, ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bvo, hey_tb.sel_contents), v_out->storage->byte_len);
        ran_gpu = 1;
        hey_tensor_record_dispatch(p->dtype, dev, "metal_adamw", reason, "");
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (!ran_gpu && dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(pc); hey_tensor_release(gc); hey_tensor_release(mc); hey_tensor_release(vc);
      hey_tensor_release(p_out); hey_tensor_release(m_out); hey_tensor_release(v_out);
      hey_runtime_error("tensor.adamw_step: Metal GPU execution failed on explicit Device.gpu()");
      return hey_llvm_box_value(hey_nil());
    }
    if (!ran_gpu) reason = "gpu_kernel_failed";
  }
#endif

  if (!ran_gpu) {
    double decay_factor = 1.0 - lr * weight_decay;
    double omb1 = 1.0 - beta1;
    double omb2 = 1.0 - beta2;
    for (size_t i = 0; i < p->numel; i++) {
      double pv = hey_tensor_read_elem_f64(up, up->offset + i);
      double gv = hey_tensor_read_elem_f64(ug, ug->offset + i);
      double mv = hey_tensor_read_elem_f64(um, um->offset + i);
      double vv = hey_tensor_read_elem_f64(uv, uv->offset + i);
      double mn = beta1 * mv + omb1 * gv;
      double vn = beta2 * vv + omb2 * gv * gv;
      double m_hat = mn * inv_bc1;
      double v_hat = vn * inv_bc2;
      double pn = pv * decay_factor - lr * m_hat / (sqrt(v_hat) + eps);
      hey_tensor_write_elem_f64(p_out, i, pn);
      hey_tensor_write_elem_f64(m_out, i, mn);
      hey_tensor_write_elem_f64(v_out, i, vn);
    }
    hey_tensor_record_dispatch(p->dtype, dev, (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused_adamw", reason, reason);
  }

  hey_tensor_release(pc); hey_tensor_release(gc); hey_tensor_release(mc); hey_tensor_release(vc);
  if (!hey_tensor_check_finite_buffer(p_out) || !hey_tensor_check_finite_buffer(m_out) || !hey_tensor_check_finite_buffer(v_out)) {
    hey_tensor_release(p_out); hey_tensor_release(m_out); hey_tensor_release(v_out);
    return hey_llvm_box_value(hey_nil());
  }

  HeyJsonObject *res = hey_json_object_new();
  hey_json_object_set_take(res, "param", hey_tensor_value_take(p_out));
  hey_json_object_set_take(res, "m", hey_tensor_value_take(m_out));
  hey_json_object_set_take(res, "v", hey_tensor_value_take(v_out));
  return hey_llvm_box_value(hey_json_value_take(res));
}

/* ----------------------------------------------------------------------------
 * 3. INT8 & INT4 Per-Group Quantization + On-The-Fly Dequant Quantized GEMM
 * ---------------------------------------------------------------------------- */

static HeyTensor *hey_tensor_quantize_core(const HeyTensor *src, uint8_t qdtype, int64_t group_size_in) {
  hey_tensor_backends_ensure();
  if (src->ndim == 0 || !hey_tensor_is_float_dtype(src->dtype)) {
    hey_runtime_error("tensor.quantize expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  size_t cols = (size_t)src->shape[src->ndim - 1];
  size_t rows = (cols > 0) ? (src->numel / cols) : 0u;
  if (group_size_in <= 0) group_size_in = 32;
  uint32_t gs = (uint32_t)group_size_in;
  if (cols > 0 && (size_t)gs > cols) gs = (uint32_t)cols;
  size_t num_groups = (cols > 0) ? ((cols + gs - 1u) / gs) : 0u;
  size_t total_scales = rows * num_groups;

  HeyTensor *q = hey_tensor_alloc_new(src->ndim, src->shape, qdtype, src->device_pref, 1);
  if (!q) return NULL;
  if (!hey_tensor_storage_alloc_qscales(q->storage, total_scales, gs, src->device_pref)) {
    hey_tensor_release(q);
    return NULL;
  }
  if (src->numel == 0) return q;

  HeyTensor *sc = src->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(src, src->dtype, src->device_pref);
  const HeyTensor *us = sc ? sc : src;
  double qmax = (qdtype == HEY_TENSOR_QINT8) ? 127.0 : 7.0;

  for (size_t r = 0; r < rows; r++) {
    for (size_t g = 0; g < num_groups; g++) {
      size_t c0 = g * (size_t)gs;
      size_t c1 = c0 + (size_t)gs;
      if (c1 > cols) c1 = cols;
      double amax = 0.0;
      for (size_t c = c0; c < c1; c++) {
        double v = fabs(hey_tensor_read_elem_f64(us, us->offset + r * cols + c));
        if (v > amax) amax = v;
      }
      float scale_f = (amax > 0.0) ? (float)(amax / qmax) : 1.0f;
      uint16_t scale_h = hey_f32_to_f16(scale_f);
      float eff_scale = hey_f16_to_f32(scale_h);
      if (eff_scale <= 0.0f) { scale_h = hey_f32_to_f16(1.0f); eff_scale = 1.0f; }
      q->storage->q_scales[r * num_groups + g] = scale_h;
      double inv_scale = 1.0 / (double)eff_scale;

      if (qdtype == HEY_TENSOR_QINT8) {
        int8_t *dst = (int8_t *)q->storage->data;
        for (size_t c = c0; c < c1; c++) {
          double v = hey_tensor_read_elem_f64(us, us->offset + r * cols + c);
          long qi = lrint(v * inv_scale);
          if (qi < -127) qi = -127;
          if (qi > 127) qi = 127;
          dst[r * cols + c] = (int8_t)qi;
        }
      } else {
        uint8_t *dst = (uint8_t *)q->storage->data;
        for (size_t c = c0; c < c1; c++) {
          double v = hey_tensor_read_elem_f64(us, us->offset + r * cols + c);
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
  hey_tensor_release(sc);
  return q;
}

HeyValue *hey_llvm_tensor_quantize_int8_value(HeyValue *t_v, int64_t group_size) {
  HeyTensor *t = hey_tensor_require(t_v, "quantize_int8");
  if (!t) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_quantize_core(t, HEY_TENSOR_QINT8, group_size)));
}

HeyValue *hey_llvm_tensor_quantize_int4_value(HeyValue *t_v, int64_t group_size) {
  HeyTensor *t = hey_tensor_require(t_v, "quantize_int4");
  if (!t) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_quantize_core(t, HEY_TENSOR_QINT4, group_size)));
}

HeyValue *hey_llvm_tensor_dequantize_value(HeyValue *q_v) {
  hey_tensor_backends_ensure();
  HeyTensor *q = hey_tensor_require(q_v, "dequantize");
  if (!q) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_is_quant_dtype(q->dtype)) {
    hey_runtime_error("tensor.dequantize expects a qint8 or qint4 tensor");
    return hey_llvm_box_value(hey_nil());
  }
  int q_res = (q->offset == 0 && q->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_ELEMENTWISE;
  work.op_name = "tensor.dequantize";
  work.dtype = q->dtype;
  work.gpu_dtype_ok = hey_hw_prof.is_metal ? 1 : 0;
  work.gpu_param_ok = 1;
  work.io_bytes = (double)q->numel * 5.0;
  work.non_resident_bytes = q_res ? 0.0 : (double)q->storage->byte_len;
  work.peak_buf_bytes = (double)q->numel * 4.0;
  work.numel = q->numel;
  work.all_resident = q_res;
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, q->device_pref);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return hey_llvm_box_value(hey_nil());
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  HeyTensor *out = hey_tensor_alloc_new_with_storage(q->ndim, q->shape, HEY_TENSOR_F32, out_dev, storage_dev, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  if (q->numel == 0) {
    hey_tensor_record_dispatch(q->dtype, dev, "empty", "empty_input", "empty_input");
    return hey_llvm_box_value(hey_tensor_value_take(out));
  }

  size_t cols = (size_t)q->shape[q->ndim - 1];
  size_t rows = (cols > 0) ? (q->numel / cols) : 0u;
  uint32_t gs = q->storage->q_group_size ? q->storage->q_group_size : 32u;
  size_t num_groups = (cols + gs - 1u) / gs;

#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available && hey_metal_shaders_ensure()) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    size_t oq = 0, oo = 0;
    void *bq = hey_metal_tensor_buffer(q, &rlist, &oq);
    void *bs = hey_metal_qscales_buffer(q, &rlist);
    void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
    void *pso = (q->dtype == HEY_TENSOR_QINT8) ? hey_tb.pso_dequant_qint8_f32 : hey_tb.pso_dequant_qint4_f32;
    int ran = 0;
    if (bq && bs && bo && pso) {
      typedef void *(*ObjNoArgFn)(void *, void *);
      void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
      void *bufs[3] = { bq, bs, bo };
      size_t offs[3] = { oq, 0u, oo };
      HeyMtlDequantParams dp = { (uint64_t)rows, (uint64_t)cols, (uint64_t)num_groups, gs, 0u };
      hey_metal_encode_1d_dispatch(cb, pso, q->numel, bufs, offs, 3u, &dp, sizeof(dp), 3u);
      if (hey_metal_commit_and_wait(cb)) {
        if (!out->storage->is_metal_shared) {
          const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
          memcpy(out->storage->data, src, out->storage->byte_len);
        }
        ran = 1;
        hey_tensor_record_dispatch(q->dtype, dev, (q->dtype == HEY_TENSOR_QINT8) ? "metal_dequant_qint8" : "metal_dequant_qint4", reason, "");
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) return hey_llvm_box_value(hey_tensor_value_take(out));
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(out);
      hey_runtime_error("tensor.dequantize: Metal GPU execution failed on explicit Device.gpu()");
      return hey_llvm_box_value(hey_nil());
    }
    reason = "gpu_kernel_failed";
  }
#endif

  float *dst = (float *)out->storage->data;
  const uint16_t *scales = q->storage->q_scales;
  if (q->dtype == HEY_TENSOR_QINT8) {
    const int8_t *src = (const int8_t *)q->storage->data;
    for (size_t r = 0; r < rows; r++) {
      for (size_t c = 0; c < cols; c++) {
        float sc = hey_f16_to_f32(scales[r * num_groups + c / gs]);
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
        float sc = hey_f16_to_f32(scales[r * num_groups + c / gs]);
        dst[flat] = (float)(nib - 8) * sc;
      }
    }
  }
  hey_tensor_record_dispatch(q->dtype, dev, "cpu_dequant", reason, reason);
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

/* Fused on-the-fly dequantizing quantized GEMM/GEMV: X[M,K] (or [B,M,K]) @ Q_weight[K,N] -> Y[M,N] (f32). */
HeyValue *hey_llvm_tensor_matmul_quantized_value(HeyValue *x_v, HeyValue *qw_v) {
  hey_tensor_backends_ensure();
  HeyTensor *x = hey_tensor_require(x_v, "matmul_quantized");
  HeyTensor *qw = hey_tensor_require(qw_v, "matmul_quantized");
  if (!x || !qw) return hey_llvm_box_value(hey_nil());
  if ((x->ndim != 2 && x->ndim != 3) || qw->ndim != 2 ||
      !hey_tensor_is_float_dtype(x->dtype) || !hey_tensor_is_quant_dtype(qw->dtype)) {
    hey_runtime_error("tensor.matmul_quantized expects float X ([M,K] or [B,M,K]) and 2D qint8/qint4 weight [K,N]");
    return hey_llvm_box_value(hey_nil());
  }
  size_t batch = (x->ndim == 3) ? (size_t)x->shape[0] : 1u;
  size_t M = (size_t)x->shape[x->ndim - 2];
  size_t K = (size_t)x->shape[x->ndim - 1];
  size_t K2 = (size_t)qw->shape[0];
  size_t N = (size_t)qw->shape[1];
  if (K != K2) {
    hey_runtime_error("tensor.matmul_quantized inner dimension mismatch");
    return hey_llvm_box_value(hey_nil());
  }

  uint8_t req_dev = x->device_pref;
  if (qw->device_pref == HEY_TENSOR_DEV_GPU) req_dev = HEY_TENSOR_DEV_GPU;
  else if (req_dev == HEY_TENSOR_DEV_AUTO && qw->device_pref != HEY_TENSOR_DEV_AUTO) req_dev = qw->device_pref;

  size_t flops = 2u * batch * M * N * K;
  double x_b = (double)(batch * M * K) * 4.0;
  double w_b = (double)qw->storage->byte_len;
  int x_res = (x->dtype == HEY_TENSOR_F32 && x->is_contiguous && x->offset == 0 && x->storage->is_metal_shared);
  int w_res = (qw->offset == 0 && qw->storage->is_metal_shared);
  HeyTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = HEY_TOP_MATMUL_QUANT;
  work.op_name = "tensor.matmul_quantized";
  work.dtype = qw->dtype;
  work.gpu_dtype_ok = hey_hw_prof.is_metal ? 1 : 0;
  work.gpu_param_ok = 1;
  work.flops = (double)flops;
  work.io_bytes = x_b + w_b + (double)(batch * M * N) * 4.0;
  work.non_resident_bytes = (x_res ? 0.0 : x_b) + (w_res ? 0.0 : w_b);
  work.peak_buf_bytes = x_b > w_b ? x_b : w_b;
  work.all_resident = (x_res && w_res);
  HeyTensorPolicyDecision pol = hey_tensor_policy_choose(&hey_hw_prof, &work, req_dev);
  if (!pol.ok) {
    hey_runtime_error(pol.error_msg);
    return hey_llvm_box_value(hey_nil());
  }
  uint8_t dev = pol.effective_dev;
  uint8_t storage_dev = pol.want_gpu ? HEY_TENSOR_DEV_GPU : HEY_TENSOR_DEV_CPU;
  uint8_t out_dev = pol.env_forced ? HEY_TENSOR_DEV_AUTO : dev;
  const char *reason = pol.reason;

  int64_t out_shape[3];
  if (x->ndim == 2) { out_shape[0] = (int64_t)M; out_shape[1] = (int64_t)N; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)M; out_shape[2] = (int64_t)N; }

  HeyTensor *out = hey_tensor_alloc_new_with_storage(x->ndim, out_shape, HEY_TENSOR_F32, out_dev, storage_dev, (M == 0 || N == 0 || K == 0));
  if (!out) return hey_llvm_box_value(hey_nil());
  if (batch == 0 || M == 0 || N == 0 || K == 0) {
    hey_tensor_record_dispatch(qw->dtype, dev, "empty", "empty_input", "empty_input");
    return hey_llvm_box_value(hey_tensor_value_take(out));
  }

  HeyTensor *xf = (x->dtype == HEY_TENSOR_F32 && x->is_contiguous) ? NULL : hey_tensor_make_contiguous_copy(x, HEY_TENSOR_F32, storage_dev);
  const HeyTensor *ux = xf ? xf : x;
  uint32_t gs = qw->storage->q_group_size ? qw->storage->q_group_size : 32u;
  size_t num_groups = (N + gs - 1u) / gs;

#if defined(__APPLE__)
  if (pol.want_gpu && hey_tb.metal_available) {
    int ran_gpu = 0;
    if (hey_metal_shaders_ensure()) {
      void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
      HeyMtlReleaseList rlist = {NULL, 0, 0};
      size_t ox = 0, ow = 0, oo = 0;
      void *bx = hey_metal_tensor_buffer(ux, &rlist, &ox);
      void *bw = hey_metal_tensor_buffer(qw, &rlist, &ow);
      void *bs = hey_metal_qscales_buffer(qw, &rlist);
      void *bo = hey_metal_tensor_buffer(out, &rlist, &oo);
      void *pso = (qw->dtype == HEY_TENSOR_QINT8) ? hey_tb.pso_matmul_qint8_f32 : hey_tb.pso_matmul_qint4_f32;
      if (bx && bw && bs && bo && pso) {
        typedef void *(*ObjNoArgFn)(void *, void *);
        void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
        void *bufs[4] = { bx, bw, bs, bo };
        size_t offs[4] = { ox, ow, 0u, oo };
        HeyMtlQuantGemmParams qp = { (uint32_t)batch, (uint32_t)M, (uint32_t)N, (uint32_t)K, gs, (uint32_t)num_groups };
        HeyMtlSize grid_tg = { (N + 15u) / 16u, (M + 15u) / 16u, batch };
        HeyMtlSize tg_sz = { 16u, 16u, 1u };
        hey_metal_encode_tg_dispatch(cb, pso, grid_tg, tg_sz, bufs, offs, 4u, &qp, sizeof(qp), 4u);
        if (hey_metal_commit_and_wait(cb)) {
          if (!out->storage->is_metal_shared) {
            const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bo, hey_tb.sel_contents);
            memcpy(out->storage->data, src, out->storage->byte_len);
          }
          ran_gpu = 1;
          hey_tensor_record_dispatch(qw->dtype, dev, (qw->dtype == HEY_TENSOR_QINT8) ? "metal_matmul_qint8" : "metal_matmul_qint4", reason, "");
        }
      }
      hey_mtl_release_list_drain(&rlist);
      if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    }
    if (ran_gpu) {
      hey_tensor_release(xf);
      hey_tensor_cooperative_yield(flops);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
      return hey_llvm_box_value(hey_tensor_value_take(out));
    }
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(xf); hey_tensor_release(out);
      hey_runtime_error("tensor.matmul_quantized: Metal GPU execution failed on explicit Device.gpu()");
      return hey_llvm_box_value(hey_nil());
    }
    reason = "gpu_kernel_failed";
  }
#endif

  /* Fused on-the-fly dequantizing CPU ikj GEMM (zero full-matrix dequant allocation!). */
  const float *px = (const float *)ux->storage->data + ux->offset;
  float *py = (float *)out->storage->data;
  const uint16_t *scales = qw->storage->q_scales;
  float *w_row_buf = (float *)hey_xmalloc(N * sizeof(float));
  memset(py, 0, out->numel * sizeof(float));
  for (size_t k = 0; k < K; k++) {
    /* Dequantize only ONE row (N floats) into L1 cache and reuse across all B*M rows! */
    const uint16_t *srow = scales + k * num_groups;
    if (qw->dtype == HEY_TENSOR_QINT8) {
      const int8_t *wrow = (const int8_t *)qw->storage->data + k * N;
      for (size_t g = 0; g < num_groups; g++) {
        float sc = hey_f16_to_f32(srow[g]);
        size_t j0 = g * (size_t)gs;
        size_t j1 = j0 + (size_t)gs;
        if (j1 > N) j1 = N;
        for (size_t j = j0; j < j1; j++) w_row_buf[j] = (float)wrow[j] * sc;
      }
    } else {
      const uint8_t *wq = (const uint8_t *)qw->storage->data;
      for (size_t g = 0; g < num_groups; g++) {
        float sc = hey_f16_to_f32(srow[g]);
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
  hey_tensor_record_dispatch(qw->dtype, dev, (qw->dtype == HEY_TENSOR_QINT8) ? "cpu_matmul_qint8" : "cpu_matmul_qint4", reason, reason);
  hey_tensor_release(xf);
  hey_tensor_cooperative_yield(flops);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

