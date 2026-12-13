// SPDX-License-Identifier: Apache-2.0
/* ----------------------------------------------------------------------------
 * 4. Lazy Graph Capture & Single-Command-Buffer Metal 4 Fused Execution
 *
 * Op codes:
 *   0=INPUT, 1=MATMUL, 2=ADD, 3=SUB, 4=MUL, 5=SCALE, 6=RELU, 7=GELU,
 *   8=SILU, 9=SWIGLU, 10=RMS_NORM, 11=LAYER_NORM, 12=SOFTMAX
 * ---------------------------------------------------------------------------- */

enum {
  JYT_GOP_INPUT      = 0,
  JYT_GOP_MATMUL     = 1,
  JYT_GOP_ADD        = 2,
  JYT_GOP_SUB        = 3,
  JYT_GOP_MUL        = 4,
  JYT_GOP_SCALE      = 5,
  JYT_GOP_RELU       = 6,
  JYT_GOP_GELU       = 7,
  JYT_GOP_SILU       = 8,
  JYT_GOP_SWIGLU     = 9,
  JYT_GOP_RMS_NORM   = 10,
  JYT_GOP_LAYER_NORM = 11,
  JYT_GOP_SOFTMAX    = 12
};

static int jyt_graph_array_read_i64(JytJsonArray *arr, size_t i, int64_t *out) {
  if (!arr || i >= arr->count) return 0;
  JytArrayRepr r = jyt_json_array_repr(arr);
  if (r == JYT_ARRAY_REPR_I64) { *out = arr->storage.i64_items[i]; return 1; }
  JytValue v = jyt_json_array_get_elem(arr, i);
  return jyt_tensor_extract_i64(&v, out);
}

static int jyt_graph_array_read_f64(JytJsonArray *arr, size_t i, double *out) {
  if (!arr || i >= arr->count) return 0;
  JytArrayRepr r = jyt_json_array_repr(arr);
  if (r == JYT_ARRAY_REPR_F64) { *out = arr->storage.f64_items[i]; return 1; }
  JytValue v = jyt_json_array_get_elem(arr, i);
  return jyt_tensor_extract_number_f64(&v, out);
}

JytValue *jyt_llvm_tensor_graph_eval_value(JytValue *ops_v, JytValue *a_ids_v, JytValue *b_ids_v,
                                           JytValue *scalars_v, JytValue *inputs_v,
                                           JytValue *out_ids_v, JytValue *dev_v) {
  jyt_tensor_ensure_ops();
  jyt_tensor_backends_ensure();
  if (!ops_v || ((uintptr_t)ops_v & 1u) != 0u || ops_v->kind != JYT_ARRAY || !ops_v->as.array_value ||
      !a_ids_v || ((uintptr_t)a_ids_v & 1u) != 0u || a_ids_v->kind != JYT_ARRAY || !a_ids_v->as.array_value ||
      !b_ids_v || ((uintptr_t)b_ids_v & 1u) != 0u || b_ids_v->kind != JYT_ARRAY || !b_ids_v->as.array_value ||
      !scalars_v || ((uintptr_t)scalars_v & 1u) != 0u || scalars_v->kind != JYT_ARRAY || !scalars_v->as.array_value ||
      !inputs_v || ((uintptr_t)inputs_v & 1u) != 0u || inputs_v->kind != JYT_ARRAY || !inputs_v->as.array_value ||
      !out_ids_v || ((uintptr_t)out_ids_v & 1u) != 0u || out_ids_v->kind != JYT_ARRAY || !out_ids_v->as.array_value) {
    jyt_runtime_error("tensor.graph_eval: invalid graph structure");
    return jyt_llvm_box_value(jyt_nil());
  }

  uint8_t dev = JYT_TENSOR_DEV_AUTO;
  if (!jyt_tensor_parse_device(dev_v, &dev)) return jyt_llvm_box_value(jyt_nil());

  JytJsonArray *ops_a = ops_v->as.array_value;
  JytJsonArray *a_a = a_ids_v->as.array_value;
  JytJsonArray *b_a = b_ids_v->as.array_value;
  JytJsonArray *s_a = scalars_v->as.array_value;
  JytJsonArray *in_a = inputs_v->as.array_value;
  JytJsonArray *out_a = out_ids_v->as.array_value;
  size_t N = ops_a->count;
  if (N == 0 || a_a->count != N || b_a->count != N || s_a->count != N) {
    jyt_runtime_error("tensor.graph_eval: malformed graph node tables");
    return jyt_llvm_box_value(jyt_nil());
  }

  int64_t *ops = (int64_t *)jyt_xmalloc(N * sizeof(int64_t));
  int64_t *aid = (int64_t *)jyt_xmalloc(N * sizeof(int64_t));
  int64_t *bid = (int64_t *)jyt_xmalloc(N * sizeof(int64_t));
  double *sc = (double *)jyt_xmalloc(N * sizeof(double));
  JytTensor **vals = (JytTensor **)jyt_xmalloc(N * sizeof(JytTensor *));
  memset(vals, 0, N * sizeof(JytTensor *));

  int all_gpu_dtype = 1;
  int has_f16 = 0;
  uint8_t first_dtype = JYT_TENSOR_F32;
  int seen_input = 0;
  size_t compute_ops = 0;
  uint8_t inferred_dev = dev;

  for (size_t i = 0; i < N; i++) {
    if (!jyt_graph_array_read_i64(ops_a, i, &ops[i]) ||
        !jyt_graph_array_read_i64(a_a, i, &aid[i]) ||
        !jyt_graph_array_read_i64(b_a, i, &bid[i]) ||
        !jyt_graph_array_read_f64(s_a, i, &sc[i])) {
      jyt_runtime_error("tensor.graph_eval: failed reading graph node metadata");
      goto fail_cleanup;
    }
    if (ops[i] == JYT_GOP_INPUT) {
      if (aid[i] < 0 || (size_t)aid[i] >= in_a->count) {
        jyt_runtime_error("tensor.graph_eval: input tensor index out of range");
        goto fail_cleanup;
      }
      JytValue iv = jyt_json_array_get_elem(in_a, (size_t)aid[i]);
      if (iv.kind != JYT_TENSOR || !iv.as.tensor_value) {
        jyt_runtime_error("tensor.graph_eval: input entry is not a Tensor");
        goto fail_cleanup;
      }
      JytTensor *t = iv.as.tensor_value;
      jyt_tensor_retain(t);
      vals[i] = t;
      if (!seen_input) { first_dtype = t->dtype; seen_input = 1; }
      if (t->dtype == JYT_TENSOR_F16) has_f16 = 1;
      if (t->dtype != JYT_TENSOR_F32 && t->dtype != JYT_TENSOR_F16) all_gpu_dtype = 0;
      if (inferred_dev == JYT_TENSOR_DEV_AUTO && t->device_pref != JYT_TENSOR_DEV_AUTO) inferred_dev = t->device_pref;
    } else {
      compute_ops++;
    }
  }

  /* Concrete O(N) shape & roofline work estimation for auto graph placement. */
  typedef struct { uint8_t ndim; uint8_t dtype; int64_t s[4]; size_t numel; } JytGraphShape;
  JytGraphShape *gshapes = (JytGraphShape *)jyt_xmalloc(N * sizeof(JytGraphShape));
  memset(gshapes, 0, N * sizeof(JytGraphShape));
  double graph_matmul_flops = 0.0;
  double graph_matmul_io_bytes = 0.0;
  double graph_elem_ops = 0.0;
  double graph_elem_bytes = 0.0;
  double graph_non_resident_bytes = 0.0;
  double graph_peak_buf_bytes = 0.0;

  for (size_t i = 0; i < N; i++) {
    if (ops[i] == JYT_GOP_INPUT) {
      const JytTensor *t = vals[i];
      gshapes[i].ndim = t->ndim;
      gshapes[i].dtype = t->dtype;
      gshapes[i].numel = t->numel;
      for (uint8_t d = 0; d < t->ndim && d < 4u; d++) gshapes[i].s[d] = t->shape[d];
      double bsz = (double)t->numel * (double)jyt_tensor_dtype_size(t->dtype);
      if (bsz > graph_peak_buf_bytes) graph_peak_buf_bytes = bsz;
      if (!t->is_contiguous || !t->storage->is_metal_shared) graph_non_resident_bytes += bsz;
      continue;
    }
    int64_t ia = aid[i], ib = bid[i];
    if (ia < 0 || (size_t)ia >= i) continue;
    const JytGraphShape *sa = &gshapes[ia];
    const JytGraphShape *sb = (ib >= 0 && (size_t)ib < i) ? &gshapes[ib] : NULL;
    size_t es = jyt_tensor_dtype_size(sa->dtype);
    if (ops[i] == JYT_GOP_MATMUL && sb && sa->ndim == sb->ndim && (sa->ndim == 2 || sa->ndim == 3)) {
      size_t batch = (sa->ndim == 3) ? (size_t)sa->s[0] : 1u;
      size_t M = (size_t)sa->s[sa->ndim - 2];
      size_t K = (size_t)sa->s[sa->ndim - 1];
      size_t Ndim = (size_t)sb->s[sb->ndim - 1];
      gshapes[i].ndim = sa->ndim;
      gshapes[i].dtype = sa->dtype;
      if (sa->ndim == 2) { gshapes[i].s[0] = (int64_t)M; gshapes[i].s[1] = (int64_t)Ndim; }
      else { gshapes[i].s[0] = (int64_t)batch; gshapes[i].s[1] = (int64_t)M; gshapes[i].s[2] = (int64_t)Ndim; }
      gshapes[i].numel = batch * M * Ndim;
      graph_matmul_flops += 2.0 * (double)batch * (double)M * (double)Ndim * (double)K;
      double io = (double)batch * ((double)M * (double)K + (double)K * (double)Ndim + (double)M * (double)Ndim) * (double)es;
      graph_matmul_io_bytes += io;
      double out_b = (double)gshapes[i].numel * (double)es;
      if (out_b > graph_peak_buf_bytes) graph_peak_buf_bytes = out_b;
    } else {
      gshapes[i] = *sa;
      graph_elem_ops += (double)sa->numel;
      graph_elem_bytes += (double)sa->numel * (double)es;
      double out_b = (double)sa->numel * (double)es;
      if (out_b > graph_peak_buf_bytes) graph_peak_buf_bytes = out_b;
    }
  }
  free(gshapes);

  /* Unified deterministic capability-calibrated policy for BOTH Metal and CUDA graphs. */
  JytTensorOpWork gwork;
  memset(&gwork, 0, sizeof(gwork));
  gwork.kind = JYT_TOP_GRAPH;
  gwork.op_name = "tensor.graph_eval";
  gwork.dtype = first_dtype;
  gwork.gpu_dtype_ok = (jyt_hw_prof.is_metal ? all_gpu_dtype : (jyt_hw_prof.is_cuda && first_dtype != JYT_TENSOR_I64));
  gwork.gpu_param_ok = 1;
  gwork.flops = graph_matmul_flops;
  gwork.io_bytes = graph_matmul_io_bytes;
  gwork.elem_ops = graph_elem_ops;
  gwork.elem_bytes = graph_elem_bytes;
  gwork.non_resident_bytes = graph_non_resident_bytes;
  gwork.peak_buf_bytes = graph_peak_buf_bytes;
  gwork.compute_ops = compute_ops;
  gwork.has_f16 = has_f16;

  JytTensorPolicyDecision gpol = jyt_tensor_policy_choose(&jyt_hw_prof, &gwork, inferred_dev);
  if (!gpol.ok) {
    jyt_runtime_error(gpol.error_msg);
    goto fail_cleanup;
  }
  inferred_dev = gpol.effective_dev;
  int want_gpu = gpol.want_gpu;
  const char *graph_policy_reason = gpol.reason;

  jyt_tensor_last_dtype = jyt_tensor_dtype_name(first_dtype);
  jyt_tensor_last_device_req = jyt_tensor_device_name(inferred_dev);
  jyt_tensor_last_fallback_reason = "";
  jyt_tensor_last_policy_reason = graph_policy_reason;
  jyt_tensor_last_setup_us = 0.0;
  jyt_tensor_last_convert_us = 0.0;
  jyt_tensor_last_sync_us = 0.0;

  int ran_gpu_graph = 0;
#if defined(__APPLE__)
  if (want_gpu && all_gpu_dtype && jyt_metal_shaders_ensure()) {
    double t_gsetup0 = jyt_tensor_now_us();
    void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
    JytMtlReleaseList rlist = {NULL, 0, 0};
    typedef void *(*ObjNoArgFn)(void *, void *);
    void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
    int gpu_ok = (cb != NULL);

    /* Keep contiguous copies of any non-contiguous inputs alive until after cb completes! */
    JytTensor **temp_inputs = (JytTensor **)jyt_xmalloc(N * sizeof(JytTensor *));
    memset(temp_inputs, 0, N * sizeof(JytTensor *));

    for (size_t i = 0; i < N && gpu_ok; i++) {
      if (ops[i] == JYT_GOP_INPUT) {
        if (!vals[i]->is_contiguous || !vals[i]->storage->is_metal_shared) {
          JytTensor *gcopy = jyt_tensor_make_contiguous_copy(vals[i], vals[i]->dtype, JYT_TENSOR_DEV_GPU);
          if (!gcopy || !gcopy->storage->mtl_buffer) { jyt_tensor_release(gcopy); gpu_ok = 0; break; }
          temp_inputs[i] = vals[i];
          vals[i] = gcopy;
        }
        continue;
      }
      int64_t ia = aid[i], ib = bid[i];
      if (ia < 0 || (size_t)ia >= i || !vals[ia]) { gpu_ok = 0; break; }
      const JytTensor *ta = vals[ia];
      const JytTensor *tb = (ib >= 0 && (size_t)ib < i) ? vals[ib] : NULL;
      int is_f16 = (ta->dtype == JYT_TENSOR_F16);

      if (ops[i] == JYT_GOP_MATMUL) {
        if (!tb || ta->ndim != tb->ndim || (ta->ndim != 2 && ta->ndim != 3) || ta->dtype != tb->dtype) { gpu_ok = 0; break; }
        size_t batch = (ta->ndim == 3) ? (size_t)ta->shape[0] : 1u;
        size_t M = (size_t)ta->shape[ta->ndim - 2];
        size_t K = (size_t)ta->shape[ta->ndim - 1];
        size_t Ndim = (size_t)tb->shape[tb->ndim - 1];
        if ((size_t)tb->shape[tb->ndim - 2] != K) { gpu_ok = 0; break; }
        int64_t os[3];
        if (ta->ndim == 2) { os[0] = (int64_t)M; os[1] = (int64_t)Ndim; }
        else { os[0] = (int64_t)batch; os[1] = (int64_t)M; os[2] = (int64_t)Ndim; }
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, os, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        if (!jyt_metal_mps_gemm_ex(ta->dtype, batch, M, Ndim, K, 0, 0, 1.0,
                                   NULL, ta->storage->mtl_buffer,
                                   NULL, tb->storage->mtl_buffer,
                                   NULL, out->storage->mtl_buffer, 1u, cb, &rlist, NULL)) {
          /* Non-MPS-aligned odd dimensions: encode tiled Metal 4 compute GEMM into same cb! */
          void *pso = is_f16 ? jyt_tb.pso_gemm_f16 : jyt_tb.pso_gemm_f32;
          if (!pso) { gpu_ok = 0; break; }
          typedef struct { uint32_t B; uint32_t M; uint32_t N; uint32_t K; } JytMtlGemmParams;
          JytMtlGemmParams gp = { (uint32_t)batch, (uint32_t)M, (uint32_t)Ndim, (uint32_t)K };
          void *bufs[3] = { ta->storage->mtl_buffer, tb->storage->mtl_buffer, out->storage->mtl_buffer };
          JytMtlSize gtg = { (Ndim + 15u) / 16u, (M + 15u) / 16u, batch };
          JytMtlSize tgs = { 16u, 16u, 1u };
          jyt_metal_encode_tg_dispatch(cb, pso, gtg, tgs, bufs, NULL, 3u, &gp, sizeof(gp), 3u);
        }
      } else if (ops[i] == JYT_GOP_ADD || ops[i] == JYT_GOP_SUB || ops[i] == JYT_GOP_MUL) {
        if (!tb || ta->dtype != tb->dtype) { gpu_ok = 0; break; }
        int bcast = (ta->ndim >= 2 && tb->ndim == 1 && ta->shape[ta->ndim - 1] == tb->shape[0]);
        if (!jyt_tensor_same_shape(ta, tb) && !bcast) { gpu_ok = 0; break; }
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[3] = { ta->storage->mtl_buffer, tb->storage->mtl_buffer, out->storage->mtl_buffer };
        JytMtlBinopParams bp = { (uint64_t)ta->numel, (uint64_t)(bcast ? (size_t)tb->shape[0] : ta->numel), (uint32_t)(ops[i] - JYT_GOP_ADD), 0u };
        jyt_metal_encode_1d_dispatch(cb, is_f16 ? jyt_tb.pso_binop_f16 : jyt_tb.pso_binop_f32, ta->numel, bufs, NULL, 3u, &bp, sizeof(bp), 3u);
      } else if (ops[i] == JYT_GOP_SCALE) {
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[2] = { ta->storage->mtl_buffer, out->storage->mtl_buffer };
        JytMtlScaleParams sp = { (uint64_t)ta->numel, (float)sc[i], 0u };
        jyt_metal_encode_1d_dispatch(cb, is_f16 ? jyt_tb.pso_scale_f16 : jyt_tb.pso_scale_f32, ta->numel, bufs, NULL, 2u, &sp, sizeof(sp), 2u);
      } else if (ops[i] == JYT_GOP_RELU || ops[i] == JYT_GOP_GELU || ops[i] == JYT_GOP_SILU) {
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[2] = { ta->storage->mtl_buffer, out->storage->mtl_buffer };
        uint64_t un = (uint64_t)ta->numel;
        void *pso = NULL;
        if (ops[i] == JYT_GOP_RELU) pso = is_f16 ? jyt_tb.pso_relu_f16 : jyt_tb.pso_relu_f32;
        else if (ops[i] == JYT_GOP_GELU) pso = is_f16 ? jyt_tb.pso_gelu_f16 : jyt_tb.pso_gelu_f32;
        else pso = is_f16 ? jyt_tb.pso_silu_f16 : jyt_tb.pso_silu_f32;
        jyt_metal_encode_1d_dispatch(cb, pso, ta->numel, bufs, NULL, 2u, &un, sizeof(un), 2u);
      } else if (ops[i] == JYT_GOP_SWIGLU) {
        if (!tb || !jyt_tensor_same_shape(ta, tb) || ta->dtype != tb->dtype) { gpu_ok = 0; break; }
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[3] = { ta->storage->mtl_buffer, tb->storage->mtl_buffer, out->storage->mtl_buffer };
        uint64_t un = (uint64_t)ta->numel;
        jyt_metal_encode_1d_dispatch(cb, is_f16 ? jyt_tb.pso_swiglu_f16 : jyt_tb.pso_swiglu_f32, ta->numel, bufs, NULL, 3u, &un, sizeof(un), 3u);
      } else if (ops[i] == JYT_GOP_RMS_NORM) {
        size_t cols = (size_t)ta->shape[ta->ndim - 1];
        size_t rows = cols ? (ta->numel / cols) : 0u;
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[3] = { ta->storage->mtl_buffer, tb ? tb->storage->mtl_buffer : ta->storage->mtl_buffer, out->storage->mtl_buffer };
        JytMtlNormParams np = { (uint64_t)rows, (uint64_t)cols, (float)sc[i], tb ? 1u : 0u };
        JytMtlSize gtg = { rows, 1u, 1u }, tgs = { 256u, 1u, 1u };
        jyt_metal_encode_tg_dispatch(cb, is_f16 ? jyt_tb.pso_rms_norm_f16 : jyt_tb.pso_rms_norm_f32, gtg, tgs, bufs, NULL, 3u, &np, sizeof(np), 3u);
      } else if (ops[i] == JYT_GOP_LAYER_NORM || ops[i] == JYT_GOP_SOFTMAX) {
        size_t cols = (size_t)ta->shape[ta->ndim - 1];
        size_t rows = cols ? (ta->numel / cols) : 0u;
        JytTensor *out = jyt_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, JYT_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { jyt_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[2] = { ta->storage->mtl_buffer, out->storage->mtl_buffer };
        JytMtlNormParams np = { (uint64_t)rows, (uint64_t)cols, (float)sc[i], 0u };
        JytMtlSize gtg = { rows, 1u, 1u }, tgs = { 256u, 1u, 1u };
        void *pso = (ops[i] == JYT_GOP_LAYER_NORM)
          ? (is_f16 ? jyt_tb.pso_layer_norm_f16 : jyt_tb.pso_layer_norm_f32)
          : (is_f16 ? jyt_tb.pso_softmax_f16 : jyt_tb.pso_softmax_f32);
        jyt_metal_encode_tg_dispatch(cb, pso, gtg, tgs, bufs, NULL, 2u, &np, sizeof(np), 2u);
      } else {
        gpu_ok = 0;
      }
    }

    if (gpu_ok) {
      /* ONE commit + ONE waitUntilCompleted for the ENTIRE DAG (Guardrail #2)! */
      double t_gsync0 = jyt_tensor_now_us();
      jyt_tensor_last_setup_us = t_gsync0 - t_gsetup0;
      if (jyt_metal_commit_and_wait(cb)) {
        jyt_tensor_last_sync_us = jyt_tensor_now_us() - t_gsync0;
        ran_gpu_graph = 1;
        jyt_tensor_record_dispatch(first_dtype, inferred_dev, "metal_graph_fused", graph_policy_reason, "");
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    for (size_t i = 0; i < N; i++) {
      if (temp_inputs[i]) jyt_tensor_release(temp_inputs[i]);
    }
    free(temp_inputs);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);

    if (!ran_gpu_graph) {
      /* Clean up any partial GPU outputs before either failing loudly or running CPU path. */
      for (size_t i = 0; i < N; i++) {
        if (ops[i] != JYT_GOP_INPUT && vals[i]) { jyt_tensor_release(vals[i]); vals[i] = NULL; }
      }
      if (inferred_dev == JYT_TENSOR_DEV_GPU) {
        jyt_runtime_error("tensor.graph_eval: Metal GPU fused graph execution failed on explicit Device.gpu()");
        goto fail_cleanup;
      }
    }
  }
#elif defined(__linux__)
  (void)all_gpu_dtype;
  if (want_gpu && jyt_tb.cuda_available) {
    /* Linux CUDA graph dispatch: offload matmul nodes to cuBLAS and keep elementwise nodes pinned cleanly. */
    for (size_t i = 0; i < N; i++) {
      if (ops[i] == JYT_GOP_INPUT) continue;
      int64_t ia = aid[i], ib = bid[i];
      if (ia < 0 || (size_t)ia >= i || !vals[ia]) {
        jyt_runtime_error("tensor.graph_eval: invalid node reference");
        goto fail_cleanup;
      }
      const JytTensor *ta = vals[ia];
      const JytTensor *tb = (ib >= 0 && (size_t)ib < i) ? vals[ib] : NULL;
      JytTensor *res = NULL;
      switch (ops[i]) {
        case JYT_GOP_MATMUL:     res = tb ? jyt_tensor_matmul_core_ex_dev(ta, tb, 1.0, 1u, JYT_TENSOR_DEV_GPU) : NULL; break;
        case JYT_GOP_ADD:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 0, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_SUB:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 1, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_MUL:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 2, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_SCALE:      res = jyt_tensor_scale_core_dev(ta, sc[i], JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_RELU:       res = jyt_tensor_relu_core_dev(ta, JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_GELU:       res = jyt_tensor_gelu_core_dev(ta, JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_SILU:       res = jyt_tensor_silu_core_dev(ta, JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_SWIGLU:     res = tb ? jyt_tensor_swiglu_core_dev(ta, tb, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_RMS_NORM:   res = jyt_tensor_rms_norm_core_dev(ta, tb, sc[i], JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_LAYER_NORM: res = jyt_tensor_layer_norm_core_dev(ta, sc[i], JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_SOFTMAX:    res = jyt_tensor_softmax_core_dev(ta, JYT_TENSOR_DEV_CPU); break;
        default: break;
      }
      if (!res) goto fail_cleanup;
      vals[i] = res;
    }
    ran_gpu_graph = 1;
    jyt_tensor_record_dispatch(first_dtype, inferred_dev, "cuda_graph", graph_policy_reason, "");
  }
#else
  (void)all_gpu_dtype;
#endif

  if (!ran_gpu_graph) {
    /* Pass cpu_op_dev into EVERY op so CPU-routed graphs NEVER bounce large nodes back to Metal. */
    uint8_t cpu_op_dev = (inferred_dev == JYT_TENSOR_DEV_SCALAR) ? JYT_TENSOR_DEV_SCALAR : JYT_TENSOR_DEV_CPU;
    for (size_t i = 0; i < N; i++) {
      if (ops[i] == JYT_GOP_INPUT) continue;
      int64_t ia = aid[i], ib = bid[i];
      if (ia < 0 || (size_t)ia >= i || !vals[ia]) {
        jyt_runtime_error("tensor.graph_eval: invalid node reference");
        goto fail_cleanup;
      }
      const JytTensor *ta = vals[ia];
      const JytTensor *tb = (ib >= 0 && (size_t)ib < i) ? vals[ib] : NULL;
      JytTensor *res = NULL;
      switch (ops[i]) {
        case JYT_GOP_MATMUL:     res = tb ? jyt_tensor_matmul_core_ex_dev(ta, tb, 1.0, 1u, cpu_op_dev) : NULL; break;
        case JYT_GOP_ADD:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 0, cpu_op_dev) : NULL; break;
        case JYT_GOP_SUB:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 1, cpu_op_dev) : NULL; break;
        case JYT_GOP_MUL:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 2, cpu_op_dev) : NULL; break;
        case JYT_GOP_SCALE:      res = jyt_tensor_scale_core_dev(ta, sc[i], cpu_op_dev); break;
        case JYT_GOP_RELU:       res = jyt_tensor_relu_core_dev(ta, cpu_op_dev); break;
        case JYT_GOP_GELU:       res = jyt_tensor_gelu_core_dev(ta, cpu_op_dev); break;
        case JYT_GOP_SILU:       res = jyt_tensor_silu_core_dev(ta, cpu_op_dev); break;
        case JYT_GOP_SWIGLU:     res = tb ? jyt_tensor_swiglu_core_dev(ta, tb, cpu_op_dev) : NULL; break;
        case JYT_GOP_RMS_NORM:   res = jyt_tensor_rms_norm_core_dev(ta, tb, sc[i], cpu_op_dev); break;
        case JYT_GOP_LAYER_NORM: res = jyt_tensor_layer_norm_core_dev(ta, sc[i], cpu_op_dev); break;
        case JYT_GOP_SOFTMAX:    res = jyt_tensor_softmax_core_dev(ta, cpu_op_dev); break;
        default: break;
      }
      if (!res) goto fail_cleanup;
      vals[i] = res;
    }
    if (want_gpu) graph_policy_reason = "gpu_kernel_failed";
    jyt_tensor_record_dispatch(first_dtype, inferred_dev,
                               (inferred_dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar_graph" : "cpu_graph_fused",
                               graph_policy_reason, graph_policy_reason);
  }

  JytJsonArray *out_arr = jyt_json_array_new();
  for (size_t k = 0; k < out_a->count; k++) {
    int64_t oid = -1;
    if (!jyt_graph_array_read_i64(out_a, k, &oid) || oid < 0 || (size_t)oid >= N || !vals[oid]) {
      jyt_json_array_release(out_arr);
      jyt_runtime_error("tensor.graph_eval: output node id out of range");
      goto fail_cleanup;
    }
    if (!jyt_tensor_check_finite_buffer(vals[oid])) {
      jyt_json_array_release(out_arr);
      goto fail_cleanup;
    }
    jyt_tensor_retain(vals[oid]);
    jyt_json_array_append_take(out_arr, jyt_tensor_value_take(vals[oid]));
  }

  for (size_t i = 0; i < N; i++) jyt_tensor_release(vals[i]);
  free(vals); free(ops); free(aid); free(bid); free(sc);
  jyt_tensor_cooperative_yield(compute_ops * 1000000u);
  return jyt_llvm_box_value(jyt_json_array_value_take(out_arr));

fail_cleanup:
  for (size_t i = 0; i < N; i++) jyt_tensor_release(vals[i]);
  free(vals); free(ops); free(aid); free(bid); free(sc);
  return jyt_llvm_box_value(jyt_nil());
}

/* ============================================================================
 * Native Near-Data Row-Wise Reductions: argmax_rows & top_k_rows
 * Deterministic smallest-index tie-breaking, strict NaN rejection, zero full-matrix boxing.
 * ============================================================================ */

typedef struct JytTopKPair {
  double val;
  int64_t idx;
} JytTopKPair;

static inline int jyt_topk_better(double va, int64_t ia, double vb, int64_t ib) {
  return (va > vb) || (va == vb && ia < ib);
}

static inline int jyt_topk_worse(JytTopKPair a, JytTopKPair b) {
  return (a.val < b.val) || (a.val == b.val && a.idx > b.idx);
}

static inline void jyt_topk_heap_sift_down(JytTopKPair *h, size_t n, size_t pos) {
  for (;;) {
    size_t left = 2u * pos + 1u;
    if (left >= n) break;
    size_t right = left + 1u;
    size_t worst = left;
    if (right < n && jyt_topk_worse(h[right], h[left])) worst = right;
    if (!jyt_topk_worse(h[worst], h[pos])) break;
    JytTopKPair tmp = h[pos];
    h[pos] = h[worst];
    h[worst] = tmp;
    pos = worst;
  }
}

static inline void jyt_topk_heap_sift_up(JytTopKPair *h, size_t pos) {
  while (pos > 0u) {
    size_t parent = (pos - 1u) >> 1u;
    if (!jyt_topk_worse(h[pos], h[parent])) break;
    JytTopKPair tmp = h[pos];
    h[pos] = h[parent];
    h[parent] = tmp;
    pos = parent;
  }
}

static void jyt_topk_sort_desc(JytTopKPair *arr, size_t k) {
  /* Extract from min-heap (worst at root) into descending order in-place. */
  for (size_t end = k; end > 1u; end--) {
    JytTopKPair tmp = arr[0];
    arr[0] = arr[end - 1u];
    arr[end - 1u] = tmp;
    jyt_topk_heap_sift_down(arr, end - 1u, 0u);
  }
}

#if defined(__APPLE__)
typedef struct JytMtlReduceRowParams {
  uint64_t rows;
  uint64_t cols;
  uint32_t k;
  uint32_t _pad;
} JytMtlReduceRowParams;

static int jyt_metal_argmax_rows(const JytTensor *u, JytTensor *out_idx, int *saw_nan_out) {
  *saw_nan_out = 0;
  if (!jyt_metal_reduce_ensure()) return 0;
  int slot = jyt_metal_finite_claim_slot();
  if (slot < 0) return 0;

  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  JytMtlReleaseList rlist = {NULL, 0, 0};
  typedef void *(*ObjNoArgFn)(void *, void *);
  int ok = 0;

  size_t offX = 0;
  double t0 = jyt_tensor_now_us();
  void *bufX = jyt_metal_tensor_buffer(u, &rlist, &offX);
  size_t out_bytes = out_idx->storage->byte_len > 0 ? out_idx->storage->byte_len : 64u;
  void *bufOut = jyt_metal_new_shared_buffer(out_bytes);
  if (bufOut) jyt_mtl_release_list_push(&rlist, bufOut);
  if (!bufX || !bufOut) goto done;

  uint32_t *flag_ptr = (uint32_t *)((char *)jyt_tb.mtl_finite_flags_ptr + (size_t)slot * 64u);
  *flag_ptr = 0u;

  void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
  if (!cb) goto done;

  size_t rows = (size_t)u->shape[0];
  size_t cols = (size_t)u->shape[1];
  JytMtlReduceRowParams rp = { (uint64_t)rows, (uint64_t)cols, 1u, 0u };
  void *bufs[3] = { bufX, bufOut, jyt_tb.mtl_finite_flags_buf };
  size_t offs[3] = { offX, 0u, (size_t)slot * 64u };
  void *pso = (u->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_argmax_rows_f16 : jyt_tb.pso_argmax_rows_f32;
  JytMtlSize gtg = { rows, 1u, 1u }, tgs = { 256u, 1u, 1u };
  jyt_metal_encode_tg_dispatch(cb, pso, gtg, tgs, bufs, offs, 3u, &rp, sizeof(rp), 3u);

  double t_sync0 = jyt_tensor_now_us();
  jyt_tensor_last_setup_us = t_sync0 - t0;
  if (jyt_metal_commit_and_wait(cb)) {
    jyt_tensor_last_sync_us = jyt_tensor_now_us() - t_sync0;
    const volatile uint32_t *vflag = (const volatile uint32_t *)flag_ptr;
    if (*vflag != 0u) {
      *saw_nan_out = 1;
      ok = 1;
    } else {
      const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufOut, jyt_tb.sel_contents);
      memcpy(out_idx->storage->data, src, out_idx->storage->byte_len);
      ok = 1;
    }
  }

done:
  jyt_metal_finite_release_slot(slot);
  jyt_mtl_release_list_drain(&rlist);
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
  return ok;
}

static int jyt_metal_top_k_rows(const JytTensor *u, size_t k, JytTensor *out_idx, JytTensor *out_val, int *saw_nan_out) {
  *saw_nan_out = 0;
  if (k == 0u || k > 32u || !jyt_metal_reduce_ensure()) return 0;
  int slot = jyt_metal_finite_claim_slot();
  if (slot < 0) return 0;

  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  JytMtlReleaseList rlist = {NULL, 0, 0};
  typedef void *(*ObjNoArgFn)(void *, void *);
  int ok = 0;

  size_t offX = 0;
  double t0 = jyt_tensor_now_us();
  void *bufX = jyt_metal_tensor_buffer(u, &rlist, &offX);
  size_t idx_bytes = out_idx->storage->byte_len > 0 ? out_idx->storage->byte_len : 64u;
  size_t val_bytes = out_val->storage->byte_len > 0 ? out_val->storage->byte_len : 64u;
  void *bufIdx = jyt_metal_new_shared_buffer(idx_bytes);
  void *bufVal = jyt_metal_new_shared_buffer(val_bytes);
  if (bufIdx) jyt_mtl_release_list_push(&rlist, bufIdx);
  if (bufVal) jyt_mtl_release_list_push(&rlist, bufVal);
  if (!bufX || !bufIdx || !bufVal) goto done;

  uint32_t *flag_ptr = (uint32_t *)((char *)jyt_tb.mtl_finite_flags_ptr + (size_t)slot * 64u);
  *flag_ptr = 0u;

  void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
  if (!cb) goto done;

  size_t rows = (size_t)u->shape[0];
  size_t cols = (size_t)u->shape[1];
  JytMtlReduceRowParams rp = { (uint64_t)rows, (uint64_t)cols, (uint32_t)k, 0u };
  void *bufs[4] = { bufX, bufIdx, bufVal, jyt_tb.mtl_finite_flags_buf };
  size_t offs[4] = { offX, 0u, 0u, (size_t)slot * 64u };
  void *pso = (u->dtype == JYT_TENSOR_F16) ? jyt_tb.pso_top_k_rows_f16 : jyt_tb.pso_top_k_rows_f32;
  JytMtlSize gtg = { rows, 1u, 1u }, tgs = { 256u, 1u, 1u };
  jyt_metal_encode_tg_dispatch(cb, pso, gtg, tgs, bufs, offs, 4u, &rp, sizeof(rp), 4u);

  double t_sync0 = jyt_tensor_now_us();
  jyt_tensor_last_setup_us = t_sync0 - t0;
  if (jyt_metal_commit_and_wait(cb)) {
    jyt_tensor_last_sync_us = jyt_tensor_now_us() - t_sync0;
    const volatile uint32_t *vflag = (const volatile uint32_t *)flag_ptr;
    if (*vflag != 0u) {
      *saw_nan_out = 1;
      ok = 1;
    } else {
      const void *src_i = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufIdx, jyt_tb.sel_contents);
      const void *src_v = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufVal, jyt_tb.sel_contents);
      memcpy(out_idx->storage->data, src_i, out_idx->storage->byte_len);
      memcpy(out_val->storage->data, src_v, out_val->storage->byte_len);
      ok = 1;
    }
  }

done:
  jyt_metal_finite_release_slot(slot);
  jyt_mtl_release_list_drain(&rlist);
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
  return ok;
}
#endif

JytValue *jyt_llvm_tensor_argmax_rows_value(JytValue *t_v) {
  jyt_tensor_ensure_ops();
  jyt_tensor_backends_ensure();
  JytTensor *t = jyt_tensor_require(t_v, "argmax_rows");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (t->ndim != 2 || jyt_tensor_is_quant_dtype(t->dtype)) {
    jyt_runtime_error("tensor.argmax_rows expects a 2D non-quantized tensor [rows, cols]");
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t rows = (size_t)t->shape[0];
  size_t cols = (size_t)t->shape[1];
  if (rows > 0 && cols == 0) {
    jyt_runtime_error("tensor.argmax_rows requires cols >= 1");
    return jyt_llvm_box_value(jyt_nil());
  }

  int t_res = (t->is_contiguous && t->offset == 0 && t->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_ARGMAX_ROWS;
  work.op_name = "tensor.argmax_rows";
  work.dtype = t->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (t->dtype == JYT_TENSOR_F32 || t->dtype == JYT_TENSOR_F16));
  work.gpu_param_ok = 1;
  work.numel = rows * cols;
  work.rows = rows;
  work.all_resident = t_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, t->device_pref);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t dev = pol.effective_dev;
  const char *reason = pol.reason;

  jyt_tensor_last_dtype = jyt_tensor_dtype_name(t->dtype);
  jyt_tensor_last_device_req = jyt_tensor_device_name(dev);
  jyt_tensor_last_fallback_reason = "";
  jyt_tensor_last_policy_reason = "";
  jyt_tensor_last_setup_us = 0.0;
  jyt_tensor_last_convert_us = 0.0;
  jyt_tensor_last_sync_us = 0.0;

  int64_t out_shape[1] = { (int64_t)rows };
  JytTensor *out = jyt_tensor_alloc_new_with_storage(1, out_shape, JYT_TENSOR_I64, JYT_TENSOR_DEV_CPU, JYT_TENSOR_DEV_CPU, 0);
  if (!out) return jyt_llvm_box_value(jyt_nil());
  if (rows == 0) {
    jyt_tensor_record_dispatch(t->dtype, dev, "empty", "empty_input", "empty_input");
    return jyt_llvm_box_value(jyt_tensor_value_take(out));
  }

  JytTensor *tc = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU);
  const JytTensor *u = tc ? tc : t;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available) {
    int saw_nan = 0;
    if (jyt_metal_argmax_rows(u, out, &saw_nan)) {
      jyt_tensor_release(tc);
      if (saw_nan) {
        jyt_tensor_release(out);
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.argmax_rows: input contains NaN");
        return jyt_llvm_box_value(jyt_nil());
      }
      jyt_tensor_record_dispatch(t->dtype, dev, "metal_argmax_rows", reason, "");
      return jyt_llvm_box_value(jyt_tensor_value_take(out));
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(tc);
      jyt_tensor_release(out);
      jyt_runtime_error("tensor.argmax_rows: Metal GPU execution failed on explicit Device.gpu()");
      return jyt_llvm_box_value(jyt_nil());
    }
    reason = "gpu_kernel_failed";
  }
#endif

  int64_t *dst = (int64_t *)out->storage->data;
  int saw_nan = 0;
  if (u->dtype == JYT_TENSOR_F32) {
    const float *p = (const float *)u->storage->data + u->offset;
    for (size_t r = 0; r < rows && !saw_nan; r++) {
      const float *row = p + r * cols;
      float best_v = row[0];
      if (isnan(best_v)) { saw_nan = 1; break; }
      size_t best_c = 0;
      for (size_t c = 1; c < cols; c++) {
        float v = row[c];
        if (isnan(v)) { saw_nan = 1; break; }
        if (v > best_v) { best_v = v; best_c = c; }
      }
      dst[r] = (int64_t)best_c;
    }
  } else if (u->dtype == JYT_TENSOR_F64) {
    const double *p = (const double *)u->storage->data + u->offset;
    for (size_t r = 0; r < rows && !saw_nan; r++) {
      const double *row = p + r * cols;
      double best_v = row[0];
      if (isnan(best_v)) { saw_nan = 1; break; }
      size_t best_c = 0;
      for (size_t c = 1; c < cols; c++) {
        double v = row[c];
        if (isnan(v)) { saw_nan = 1; break; }
        if (v > best_v) { best_v = v; best_c = c; }
      }
      dst[r] = (int64_t)best_c;
    }
  } else if (u->dtype == JYT_TENSOR_F16 || u->dtype == JYT_TENSOR_BF16) {
    const uint16_t *p = (const uint16_t *)u->storage->data + u->offset;
    int is_bf16 = (u->dtype == JYT_TENSOR_BF16);
    for (size_t r = 0; r < rows && !saw_nan; r++) {
      const uint16_t *row = p + r * cols;
      float best_v = is_bf16 ? jyt_bf16_to_f32(row[0]) : jyt_f16_to_f32(row[0]);
      if (isnan(best_v)) { saw_nan = 1; break; }
      size_t best_c = 0;
      for (size_t c = 1; c < cols; c++) {
        float v = is_bf16 ? jyt_bf16_to_f32(row[c]) : jyt_f16_to_f32(row[c]);
        if (isnan(v)) { saw_nan = 1; break; }
        if (v > best_v) { best_v = v; best_c = c; }
      }
      dst[r] = (int64_t)best_c;
    }
  } else {
    const int64_t *p = (const int64_t *)u->storage->data + u->offset;
    for (size_t r = 0; r < rows; r++) {
      const int64_t *row = p + r * cols;
      int64_t best_v = row[0];
      size_t best_c = 0;
      for (size_t c = 1; c < cols; c++) {
        if (row[c] > best_v) { best_v = row[c]; best_c = c; }
      }
      dst[r] = (int64_t)best_c;
    }
  }

  jyt_tensor_release(tc);
  if (saw_nan) {
    jyt_tensor_release(out);
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.argmax_rows: input contains NaN");
    return jyt_llvm_box_value(jyt_nil());
  }
  jyt_tensor_last_backend = "cpu_argmax_rows";
  jyt_tensor_last_fallback_reason = reason;
  jyt_tensor_last_policy_reason = reason;
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

JytValue *jyt_llvm_tensor_top_k_rows_value(JytValue *t_v, int64_t k_in) {
  jyt_tensor_ensure_ops();
  jyt_tensor_backends_ensure();
  JytTensor *t = jyt_tensor_require(t_v, "top_k_rows");
  if (!t) return jyt_llvm_box_value(jyt_nil());
  if (t->ndim != 2 || jyt_tensor_is_quant_dtype(t->dtype)) {
    jyt_runtime_error("tensor.top_k_rows expects a 2D non-quantized tensor [rows, cols]");
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t rows = (size_t)t->shape[0];
  size_t cols = (size_t)t->shape[1];
  if (k_in <= 0 || (rows > 0 && (size_t)k_in > cols)) {
    jyt_runtime_error("tensor.top_k_rows requires 1 <= k <= cols");
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t k = (size_t)k_in;

  int t_res = (t->is_contiguous && t->offset == 0 && t->storage->is_metal_shared);
  JytTensorOpWork work;
  memset(&work, 0, sizeof(work));
  work.kind = JYT_TOP_TOP_K_ROWS;
  work.op_name = "tensor.top_k_rows";
  work.dtype = t->dtype;
  work.gpu_dtype_ok = (jyt_hw_prof.is_metal && (t->dtype == JYT_TENSOR_F32 || t->dtype == JYT_TENSOR_F16));
  work.gpu_param_ok = (k <= 32u);
  work.gpu_unsupported_reason = (k > 32u) ? "auto_cpu_large_k" : NULL;
  work.gpu_param_error = "explicit Device.gpu() supports k <= 32 only";
  work.numel = rows * cols;
  work.rows = rows;
  work.all_resident = t_res;
  JytTensorPolicyDecision pol = jyt_tensor_policy_choose(&jyt_hw_prof, &work, t->device_pref);
  if (!pol.ok) {
    jyt_runtime_error(pol.error_msg);
    return jyt_llvm_box_value(jyt_nil());
  }
  uint8_t dev = pol.effective_dev;
  const char *reason = pol.reason;

  jyt_tensor_last_dtype = jyt_tensor_dtype_name(t->dtype);
  jyt_tensor_last_device_req = jyt_tensor_device_name(dev);
  jyt_tensor_last_fallback_reason = "";
  jyt_tensor_last_policy_reason = "";
  jyt_tensor_last_setup_us = 0.0;
  jyt_tensor_last_convert_us = 0.0;
  jyt_tensor_last_sync_us = 0.0;

  int64_t out_shape[2] = { (int64_t)rows, (int64_t)k };
  JytTensor *out_idx = jyt_tensor_alloc_new_with_storage(2, out_shape, JYT_TENSOR_I64, JYT_TENSOR_DEV_CPU, JYT_TENSOR_DEV_CPU, 0);
  JytTensor *out_val = out_idx ? jyt_tensor_alloc_new_with_storage(2, out_shape, t->dtype, JYT_TENSOR_DEV_CPU, JYT_TENSOR_DEV_CPU, 0) : NULL;
  if (!out_idx || !out_val) {
    jyt_tensor_release(out_idx);
    jyt_tensor_release(out_val);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (rows == 0) {
    jyt_tensor_record_dispatch(t->dtype, dev, "empty", "empty_input", "empty_input");
    JytJsonObject *obj = jyt_json_object_new();
    jyt_json_object_set_take(obj, "indices", jyt_tensor_value_take(out_idx));
    jyt_json_object_set_take(obj, "values", jyt_tensor_value_take(out_val));
    return jyt_llvm_box_value(jyt_json_value_take(obj));
  }

  JytTensor *tc = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, pol.want_gpu ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU);
  const JytTensor *u = tc ? tc : t;

#if defined(__APPLE__)
  if (pol.want_gpu && jyt_tb.metal_available) {
    int saw_nan = 0;
    if (jyt_metal_top_k_rows(u, k, out_idx, out_val, &saw_nan)) {
      jyt_tensor_release(tc);
      if (saw_nan) {
        jyt_tensor_release(out_idx);
        jyt_tensor_release(out_val);
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.top_k_rows: input contains NaN");
        return jyt_llvm_box_value(jyt_nil());
      }
      jyt_tensor_record_dispatch(t->dtype, dev, "metal_top_k_rows", reason, "");
      JytJsonObject *obj = jyt_json_object_new();
      jyt_json_object_set_take(obj, "indices", jyt_tensor_value_take(out_idx));
      jyt_json_object_set_take(obj, "values", jyt_tensor_value_take(out_val));
      return jyt_llvm_box_value(jyt_json_value_take(obj));
    }
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(tc);
      jyt_tensor_release(out_idx);
      jyt_tensor_release(out_val);
      jyt_runtime_error("tensor.top_k_rows: Metal GPU execution failed on explicit Device.gpu()");
      return jyt_llvm_box_value(jyt_nil());
    }
    reason = "gpu_kernel_failed";
  }
#endif

  JytTopKPair stack_heap[64];
  JytTopKPair *heap = (k <= 64u) ? stack_heap : (JytTopKPair *)jyt_xmalloc(k * sizeof(JytTopKPair));
  int64_t *dst_idx = (int64_t *)out_idx->storage->data;
  int saw_nan = 0;

  if (u->dtype == JYT_TENSOR_I64) {
    const int64_t *p = (const int64_t *)u->storage->data + u->offset;
    int64_t *dst_v = (int64_t *)out_val->storage->data;
    for (size_t r = 0; r < rows; r++) {
      const int64_t *row = p + r * cols;
      size_t hsz = 0;
      for (size_t c = 0; c < cols; c++) {
        double v = (double)row[c];
        if (hsz < k) {
          heap[hsz].val = v;
          heap[hsz].idx = (int64_t)c;
          jyt_topk_heap_sift_up(heap, hsz);
          hsz++;
        } else if (jyt_topk_better(v, (int64_t)c, heap[0].val, heap[0].idx)) {
          heap[0].val = v;
          heap[0].idx = (int64_t)c;
          jyt_topk_heap_sift_down(heap, k, 0u);
        }
      }
      jyt_topk_sort_desc(heap, k);
      for (size_t j = 0; j < k; j++) {
        dst_idx[r * k + j] = heap[j].idx;
        dst_v[r * k + j] = row[(size_t)heap[j].idx];
      }
    }
  } else {
    for (size_t r = 0; r < rows && !saw_nan; r++) {
      size_t row_off = u->offset + r * cols;
      size_t hsz = 0;
      for (size_t c = 0; c < cols; c++) {
        double v = 0.0;
        if (u->dtype == JYT_TENSOR_F32) v = (double)((const float *)u->storage->data)[row_off + c];
        else if (u->dtype == JYT_TENSOR_F64) v = ((const double *)u->storage->data)[row_off + c];
        else if (u->dtype == JYT_TENSOR_F16) v = (double)jyt_f16_to_f32(((const uint16_t *)u->storage->data)[row_off + c]);
        else v = (double)jyt_bf16_to_f32(((const uint16_t *)u->storage->data)[row_off + c]);
        if (isnan(v)) { saw_nan = 1; break; }
        if (hsz < k) {
          heap[hsz].val = v;
          heap[hsz].idx = (int64_t)c;
          jyt_topk_heap_sift_up(heap, hsz);
          hsz++;
        } else if (jyt_topk_better(v, (int64_t)c, heap[0].val, heap[0].idx)) {
          heap[0].val = v;
          heap[0].idx = (int64_t)c;
          jyt_topk_heap_sift_down(heap, k, 0u);
        }
      }
      if (saw_nan) break;
      jyt_topk_sort_desc(heap, k);
      for (size_t j = 0; j < k; j++) {
        dst_idx[r * k + j] = heap[j].idx;
        if (u->dtype == JYT_TENSOR_F32) ((float *)out_val->storage->data)[r * k + j] = (float)heap[j].val;
        else if (u->dtype == JYT_TENSOR_F64) ((double *)out_val->storage->data)[r * k + j] = heap[j].val;
        else if (u->dtype == JYT_TENSOR_F16) ((uint16_t *)out_val->storage->data)[r * k + j] = jyt_f32_to_f16((float)heap[j].val);
        else ((uint16_t *)out_val->storage->data)[r * k + j] = jyt_f32_to_bf16((float)heap[j].val);
      }
    }
  }

  if (heap != stack_heap) free(heap);
  jyt_tensor_release(tc);
  if (saw_nan) {
    jyt_tensor_release(out_idx);
    jyt_tensor_release(out_val);
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.top_k_rows: input contains NaN");
    return jyt_llvm_box_value(jyt_nil());
  }

  jyt_tensor_last_backend = "cpu_top_k_rows";
  jyt_tensor_last_fallback_reason = reason;
  jyt_tensor_last_policy_reason = reason;
  JytJsonObject *obj = jyt_json_object_new();
  jyt_json_object_set_take(obj, "indices", jyt_tensor_value_take(out_idx));
  jyt_json_object_set_take(obj, "values", jyt_tensor_value_take(out_val));
  return jyt_llvm_box_value(jyt_json_value_take(obj));
}

