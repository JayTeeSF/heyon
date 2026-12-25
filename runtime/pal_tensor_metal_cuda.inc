// SPDX-License-Identifier: Apache-2.0
/* ----------------------------------------------------------------------------
 * GEMM Kernels: Scalar C11, Cache-Blocked CPU, Accelerate AMX / OpenBLAS,
 * Metal 4 MPS (Zero-Copy Unified Memory), and CUDA cuBLAS
 * ---------------------------------------------------------------------------- */

static void hey_gemm_f32_scalar(const float *A, int transA, int lda,
                                const float *B, int transB, int ldb,
                                float *C, int ldc, int M, int N, int K, float alpha) {
  for (int i = 0; i < M; i++) {
    for (int j = 0; j < N; j++) {
      double acc = 0.0;
      for (int k = 0; k < K; k++) {
        float av = transA ? A[k * lda + i] : A[i * lda + k];
        float bv = transB ? B[j * ldb + k] : B[k * ldb + j];
        acc += (double)av * (double)bv;
      }
      C[i * ldc + j] = (float)(acc * (double)alpha);
    }
  }
}

static void hey_gemm_f64_scalar(const double *A, int transA, int lda,
                                const double *B, int transB, int ldb,
                                double *C, int ldc, int M, int N, int K, double alpha) {
  for (int i = 0; i < M; i++) {
    for (int j = 0; j < N; j++) {
      double acc = 0.0;
      for (int k = 0; k < K; k++) {
        double av = transA ? A[k * lda + i] : A[i * lda + k];
        double bv = transB ? B[j * ldb + k] : B[k * ldb + j];
        acc += av * bv;
      }
      C[i * ldc + j] = acc * alpha;
    }
  }
}

static void hey_gemm_i64_cpu(const int64_t *A, int transA, int lda,
                             const int64_t *B, int transB, int ldb,
                             int64_t *C, int ldc, int M, int N, int K) {
  for (int i = 0; i < M; i++) {
    int64_t *crow = C + (size_t)i * (size_t)ldc;
    for (int j = 0; j < N; j++) crow[j] = 0;
    if (!transA && !transB) {
      for (int k = 0; k < K; k++) {
        int64_t aik = A[(size_t)i * (size_t)lda + (size_t)k];
        const int64_t *brow = B + (size_t)k * (size_t)ldb;
        for (int j = 0; j < N; j++) crow[j] += aik * brow[j];
      }
    } else {
      for (int j = 0; j < N; j++) {
        int64_t acc = 0;
        for (int k = 0; k < K; k++) {
          int64_t av = transA ? A[(size_t)k * (size_t)lda + (size_t)i] : A[(size_t)i * (size_t)lda + (size_t)k];
          int64_t bv = transB ? B[(size_t)j * (size_t)ldb + (size_t)k] : B[(size_t)k * (size_t)ldb + (size_t)j];
          acc += av * bv;
        }
        crow[j] = acc;
      }
    }
  }
}

/* Cache-blocked ikj CPU fallback (auto-vectorizes to NEON/AVX2 under -O3). */
static void hey_gemm_f32_blocked(const float * restrict A, int transA, int lda,
                                 const float * restrict B, int transB, int ldb,
                                 float * restrict C, int ldc, int M, int N, int K, float alpha) {
  if (transA || transB) {
    hey_gemm_f32_scalar(A, transA, lda, B, transB, ldb, C, ldc, M, N, K, alpha);
    return;
  }
  for (int i = 0; i < M; i++) {
    memset(C + (size_t)i * (size_t)ldc, 0, (size_t)N * sizeof(float));
  }
  const int BK = 64;
  const int BN = 64;
  for (int kk = 0; kk < K; kk += BK) {
    int kend = kk + BK < K ? kk + BK : K;
    for (int jj = 0; jj < N; jj += BN) {
      int jend = jj + BN < N ? jj + BN : N;
      for (int i = 0; i < M; i++) {
        float * restrict crow = C + (size_t)i * (size_t)ldc;
        for (int k = kk; k < kend; k++) {
          float aik = A[(size_t)i * (size_t)lda + (size_t)k] * alpha;
          const float * restrict brow = B + (size_t)k * (size_t)ldb;
          for (int j = jj; j < jend; j++) {
            crow[j] += aik * brow[j];
          }
        }
      }
    }
  }
}

static void hey_gemm_f64_blocked(const double * restrict A, int transA, int lda,
                                 const double * restrict B, int transB, int ldb,
                                 double * restrict C, int ldc, int M, int N, int K, double alpha) {
  if (transA || transB) {
    hey_gemm_f64_scalar(A, transA, lda, B, transB, ldb, C, ldc, M, N, K, alpha);
    return;
  }
  for (int i = 0; i < M; i++) {
    memset(C + (size_t)i * (size_t)ldc, 0, (size_t)N * sizeof(double));
  }
  const int BK = 64;
  const int BN = 64;
  for (int kk = 0; kk < K; kk += BK) {
    int kend = kk + BK < K ? kk + BK : K;
    for (int jj = 0; jj < N; jj += BN) {
      int jend = jj + BN < N ? jj + BN : N;
      for (int i = 0; i < M; i++) {
        double * restrict crow = C + (size_t)i * (size_t)ldc;
        for (int k = kk; k < kend; k++) {
          double aik = A[(size_t)i * (size_t)lda + (size_t)k] * alpha;
          const double * restrict brow = B + (size_t)k * (size_t)ldb;
          for (int j = jj; j < jend; j++) {
            crow[j] += aik * brow[j];
          }
        }
      }
    }
  }
}

#if defined(__APPLE__)

/* ============================================================================
 * Apple Metal 4 Compute Shader Library (Lazy Compiled Once via pure-C objc_msgSend)
 * ============================================================================ */

static pthread_once_t hey_mtl_shaders_once = PTHREAD_ONCE_INIT;
static pthread_once_t hey_mtl_finite_once = PTHREAD_ONCE_INIT;

static const char hey_mtl_shader_src[] =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"\n"
"struct BinopParams { ulong n; ulong b_mod; uint op; uint _pad; };\n"
"kernel void hey_elem_binop_f32(\n"
"    device const float* a [[buffer(0)]], device const float* b [[buffer(1)]],\n"
"    device float* out [[buffer(2)]], constant BinopParams& p [[buffer(3)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    float av = a[i];\n"
"    float bv = b[i % p.b_mod];\n"
"    out[i] = (p.op == 0u) ? (av + bv) : ((p.op == 1u) ? (av - bv) : (av * bv));\n"
"  }\n"
"}\n"
"kernel void hey_elem_binop_f16(\n"
"    device const half* a [[buffer(0)]], device const half* b [[buffer(1)]],\n"
"    device half* out [[buffer(2)]], constant BinopParams& p [[buffer(3)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    float av = float(a[i]);\n"
"    float bv = float(b[i % p.b_mod]);\n"
"    float r = (p.op == 0u) ? (av + bv) : ((p.op == 1u) ? (av - bv) : (av * bv));\n"
"    out[i] = half(r);\n"
"  }\n"
"}\n"
"\n"
"struct ScaleParams { ulong n; float scalar; uint _pad; };\n"
"kernel void hey_elem_scale_f32(\n"
"    device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"    constant ScaleParams& p [[buffer(2)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    out[i] = a[i] * p.scalar;\n"
"  }\n"
"}\n"
"kernel void hey_elem_scale_f16(\n"
"    device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"    constant ScaleParams& p [[buffer(2)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    out[i] = half(float(a[i]) * p.scalar);\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_relu_f32(device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = a[i];\n"
"    out[i] = x > 0.0f ? x : 0.0f;\n"
"  }\n"
"}\n"
"kernel void hey_relu_f16(device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    half x = a[i];\n"
"    out[i] = x > half(0.0h) ? x : half(0.0h);\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_gelu_f32(device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = a[i];\n"
"    float u = clamp(0.7978845608f * (x + 0.044715f * x * x * x), -15.0f, 15.0f);\n"
"    out[i] = 0.5f * x * (1.0f + tanh(u));\n"
"  }\n"
"}\n"
"kernel void hey_gelu_f16(device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = float(a[i]);\n"
"    float u = clamp(0.7978845608f * (x + 0.044715f * x * x * x), -15.0f, 15.0f);\n"
"    out[i] = half(0.5f * x * (1.0f + tanh(u)));\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_silu_f32(device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = a[i];\n"
"    out[i] = (x < -80.0f) ? 0.0f : (x / (1.0f + exp(-x)));\n"
"  }\n"
"}\n"
"kernel void hey_silu_f16(device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = float(a[i]);\n"
"    out[i] = half((x < -80.0f) ? 0.0f : (x / (1.0f + exp(-x))));\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_swiglu_f32(device const float* gate [[buffer(0)]], device const float* up [[buffer(1)]],\n"
"                           device float* out [[buffer(2)]], constant ulong& n [[buffer(3)]],\n"
"                           uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float g = gate[i];\n"
"    float sg = (g < -80.0f) ? 0.0f : (g / (1.0f + exp(-g)));\n"
"    out[i] = sg * up[i];\n"
"  }\n"
"}\n"
"kernel void hey_swiglu_f16(device const half* gate [[buffer(0)]], device const half* up [[buffer(1)]],\n"
"                           device half* out [[buffer(2)]], constant ulong& n [[buffer(3)]],\n"
"                           uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float g = float(gate[i]);\n"
"    float sg = (g < -80.0f) ? 0.0f : (g / (1.0f + exp(-g)));\n"
"    out[i] = half(sg * float(up[i]));\n"
"  }\n"
"}\n"
"\n"
"struct NormParams { ulong rows; ulong cols; float eps; uint flags; };\n"
"kernel void hey_rms_norm_f32(\n"
"    device const float* x [[buffer(0)]], device const float* w [[buffer(1)]],\n"
"    device float* out [[buffer(2)]], constant NormParams& p [[buffer(3)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) { float v = x[base + c]; s += v * v; }\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_rms = rsqrt(smem[0] / float(p.cols) + p.eps);\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) {\n"
"    float y = x[base + c] * inv_rms;\n"
"    if (p.flags & 1u) y *= w[c];\n"
"    out[base + c] = y;\n"
"  }\n"
"}\n"
"kernel void hey_rms_norm_f16(\n"
"    device const half* x [[buffer(0)]], device const half* w [[buffer(1)]],\n"
"    device half* out [[buffer(2)]], constant NormParams& p [[buffer(3)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) { float v = float(x[base + c]); s += v * v; }\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_rms = rsqrt(smem[0] / float(p.cols) + p.eps);\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) {\n"
"    float y = float(x[base + c]) * inv_rms;\n"
"    if (p.flags & 1u) y *= float(w[c]);\n"
"    out[base + c] = half(y);\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_layer_norm_f32(\n"
"    device const float* x [[buffer(0)]], device float* out [[buffer(1)]],\n"
"    constant NormParams& p [[buffer(2)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) s += x[base + c];\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float mean = smem[0] / float(p.cols);\n"
"  float vs = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) { float d = x[base + c] - mean; vs += d * d; }\n"
"  smem[tid] = vs;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_std = rsqrt(smem[0] / float(p.cols) + p.eps);\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) out[base + c] = (x[base + c] - mean) * inv_std;\n"
"}\n"
"kernel void hey_layer_norm_f16(\n"
"    device const half* x [[buffer(0)]], device half* out [[buffer(1)]],\n"
"    constant NormParams& p [[buffer(2)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) s += float(x[base + c]);\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float mean = smem[0] / float(p.cols);\n"
"  float vs = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) { float d = float(x[base + c]) - mean; vs += d * d; }\n"
"  smem[tid] = vs;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_std = rsqrt(smem[0] / float(p.cols) + p.eps);\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) out[base + c] = half((float(x[base + c]) - mean) * inv_std);\n"
"}\n"
"\n"
"kernel void hey_layer_norm_res_f32(\n"
"    device const float* x [[buffer(0)]], device const float* res [[buffer(1)]],\n"
"    device const float* gamma [[buffer(2)]], device const float* beta [[buffer(3)]],\n"
"    device float* out [[buffer(4)]], constant NormParams& p [[buffer(5)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) s += x[base + c] + res[base + c];\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float mean = smem[0] / float(p.cols);\n"
"  float vs = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) { float d = (x[base + c] + res[base + c]) - mean; vs += d * d; }\n"
"  smem[tid] = vs;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_std = rsqrt(smem[0] / float(p.cols) + p.eps);\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) {\n"
"    float y = ((x[base + c] + res[base + c]) - mean) * inv_std;\n"
"    if (p.flags & 1u) y *= gamma[c];\n"
"    if (p.flags & 2u) y += beta[c];\n"
"    out[base + c] = y;\n"
"  }\n"
"}\n"
"kernel void hey_layer_norm_res_f16(\n"
"    device const half* x [[buffer(0)]], device const half* res [[buffer(1)]],\n"
"    device const half* gamma [[buffer(2)]], device const half* beta [[buffer(3)]],\n"
"    device half* out [[buffer(4)]], constant NormParams& p [[buffer(5)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) s += float(x[base + c]) + float(res[base + c]);\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float mean = smem[0] / float(p.cols);\n"
"  float vs = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) { float d = (float(x[base + c]) + float(res[base + c])) - mean; vs += d * d; }\n"
"  smem[tid] = vs;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_std = rsqrt(smem[0] / float(p.cols) + p.eps);\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) {\n"
"    float y = ((float(x[base + c]) + float(res[base + c])) - mean) * inv_std;\n"
"    if (p.flags & 1u) y *= float(gamma[c]);\n"
"    if (p.flags & 2u) y += float(beta[c]);\n"
"    out[base + c] = half(y);\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_softmax_f32(\n"
"    device const float* x [[buffer(0)]], device float* out [[buffer(1)]],\n"
"    constant NormParams& p [[buffer(2)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float mx = -1.0e30f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) mx = max(mx, x[base + c]);\n"
"  smem[tid] = mx;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] = max(smem[tid], smem[tid + st]);\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float row_max = smem[0];\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) s += exp(x[base + c] - row_max);\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv = (smem[0] > 0.0f) ? (1.0f / smem[0]) : 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) out[base + c] = exp(x[base + c] - row_max) * inv;\n"
"}\n"
"kernel void hey_softmax_f16(\n"
"    device const half* x [[buffer(0)]], device half* out [[buffer(1)]],\n"
"    constant NormParams& p [[buffer(2)]],\n"
"    uint row [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  if (ulong(row) >= p.rows) return;\n"
"  threadgroup float smem[256];\n"
"  ulong base = ulong(row) * p.cols;\n"
"  float mx = -1.0e30f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) mx = max(mx, float(x[base + c]));\n"
"  smem[tid] = mx;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] = max(smem[tid], smem[tid + st]);\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float row_max = smem[0];\n"
"  float s = 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) s += exp(float(x[base + c]) - row_max);\n"
"  smem[tid] = s;\n"
"  threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  for (uint st = 128u; st > 0u; st >>= 1u) {\n"
"    if (tid < st) smem[tid] += smem[tid + st];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv = (smem[0] > 0.0f) ? (1.0f / smem[0]) : 0.0f;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256ul) out[base + c] = half(exp(float(x[base + c]) - row_max) * inv);\n"
"}\n"
"\n"
"struct AdamWParams {\n"
"  ulong n; float lr; float beta1; float beta2; float eps; float weight_decay; float inv_bc1; float inv_bc2; uint _pad;\n"
"};\n"
"kernel void hey_adamw_step_f32(\n"
"    device const float* pin [[buffer(0)]], device const float* grad [[buffer(1)]],\n"
"    device const float* min_b [[buffer(2)]], device const float* vin_b [[buffer(3)]],\n"
"    device float* pout [[buffer(4)]], device float* mout [[buffer(5)]], device float* vout [[buffer(6)]],\n"
"    constant AdamWParams& p [[buffer(7)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    float g = grad[i];\n"
"    float mn = p.beta1 * min_b[i] + (1.0f - p.beta1) * g;\n"
"    float vn = p.beta2 * vin_b[i] + (1.0f - p.beta2) * g * g;\n"
"    float m_hat = mn * p.inv_bc1;\n"
"    float v_hat = vn * p.inv_bc2;\n"
"    float p_dec = pin[i] * (1.0f - p.lr * p.weight_decay);\n"
"    pout[i] = p_dec - p.lr * m_hat / (sqrt(v_hat) + p.eps);\n"
"    mout[i] = mn;\n"
"    vout[i] = vn;\n"
"  }\n"
"}\n"
"\n"
"struct FlashAttnParams { uint B; uint Tq; uint Tk; uint D; uint Dv; float scale; uint causal; };\n"
"kernel void hey_flash_attn_f32(\n"
"    device const float* Q [[buffer(0)]], device const float* K [[buffer(1)]],\n"
"    device const float* V [[buffer(2)]], device float* O [[buffer(3)]],\n"
"    constant FlashAttnParams& p [[buffer(4)]],\n"
"    uint3 tgid [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  uint q_row = tgid.x;\n"
"  uint b = tgid.y;\n"
"  if (b >= p.B || q_row >= p.Tq) return;\n"
"  threadgroup float s_q[256];\n"
"  threadgroup float s_scores[64];\n"
"  threadgroup float s_red[64];\n"
"  device const float* Qrow = Q + (b * p.Tq + q_row) * p.D;\n"
"  device const float* Kb = K + b * p.Tk * p.D;\n"
"  device const float* Vb = V + b * p.Tk * p.Dv;\n"
"  device float* Orow = O + (b * p.Tq + q_row) * p.Dv;\n"
"  if (p.D <= 256u) {\n"
"    for (uint d = tid; d < p.D; d += 64u) s_q[d] = Qrow[d];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float reg_acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};\n"
"  float m_i = -1.0e30f;\n"
"  float l_i = 0.0f;\n"
"  uint k_limit = p.causal ? min(p.Tk, q_row + 1u) : p.Tk;\n"
"  for (uint j0 = 0u; j0 < k_limit; j0 += 64u) {\n"
"    uint j = j0 + tid;\n"
"    float sc = -1.0e30f;\n"
"    if (j < k_limit) {\n"
"      device const float* Krow = Kb + j * p.D;\n"
"      float dot = 0.0f;\n"
"      if (p.D <= 256u) {\n"
"        for (uint d = 0u; d < p.D; d++) dot += s_q[d] * Krow[d];\n"
"      } else {\n"
"        for (uint d = 0u; d < p.D; d++) dot += Qrow[d] * Krow[d];\n"
"      }\n"
"      sc = dot * p.scale;\n"
"    }\n"
"    s_scores[tid] = sc;\n"
"    s_red[tid] = sc;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint st = 32u; st > 0u; st >>= 1u) {\n"
"      if (tid < st) s_red[tid] = max(s_red[tid], s_red[tid + st]);\n"
"      threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float m_ij = s_red[0];\n"
"    float m_new = (j0 == 0u) ? m_ij : max(m_i, m_ij);\n"
"    float alpha = (j0 == 0u) ? 0.0f : exp(m_i - m_new);\n"
"    float pv = (j < k_limit) ? exp(s_scores[tid] - m_new) : 0.0f;\n"
"    s_scores[tid] = pv;\n"
"    s_red[tid] = pv;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint st = 32u; st > 0u; st >>= 1u) {\n"
"      if (tid < st) s_red[tid] += s_red[tid + st];\n"
"      threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float l_new = l_i * alpha + s_red[0];\n"
"    uint blk = min(64u, k_limit - j0);\n"
"    if (p.Dv <= 256u) {\n"
"      for (uint slot = 0u; slot < 4u; slot++) {\n"
"        uint d = tid + slot * 64u;\n"
"        if (d < p.Dv) {\n"
"          float acc = (j0 == 0u) ? 0.0f : (reg_acc[slot] * alpha);\n"
"          for (uint t = 0u; t < blk; t++) acc += s_scores[t] * Vb[(j0 + t) * p.Dv + d];\n"
"          reg_acc[slot] = acc;\n"
"        }\n"
"      }\n"
"    } else {\n"
"      for (uint d = tid; d < p.Dv; d += 64u) {\n"
"        float acc = (j0 == 0u) ? 0.0f : (Orow[d] * alpha);\n"
"        for (uint t = 0u; t < blk; t++) acc += s_scores[t] * Vb[(j0 + t) * p.Dv + d];\n"
"        Orow[d] = acc;\n"
"      }\n"
"    }\n"
"    m_i = m_new;\n"
"    l_i = l_new;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_l = (l_i > 0.0f) ? (1.0f / l_i) : 0.0f;\n"
"  if (p.Dv <= 256u) {\n"
"    for (uint slot = 0u; slot < 4u; slot++) {\n"
"      uint d = tid + slot * 64u;\n"
"      if (d < p.Dv) Orow[d] = reg_acc[slot] * inv_l;\n"
"    }\n"
"  } else {\n"
"    for (uint d = tid; d < p.Dv; d += 64u) Orow[d] *= inv_l;\n"
"  }\n"
"}\n"
"kernel void hey_flash_attn_f16(\n"
"    device const half* Q [[buffer(0)]], device const half* K [[buffer(1)]],\n"
"    device const half* V [[buffer(2)]], device half* O [[buffer(3)]],\n"
"    constant FlashAttnParams& p [[buffer(4)]],\n"
"    uint3 tgid [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  uint q_row = tgid.x;\n"
"  uint b = tgid.y;\n"
"  if (b >= p.B || q_row >= p.Tq) return;\n"
"  threadgroup float s_q[256];\n"
"  threadgroup float s_scores[64];\n"
"  threadgroup float s_red[64];\n"
"  device const half* Qrow = Q + (b * p.Tq + q_row) * p.D;\n"
"  device const half* Kb = K + b * p.Tk * p.D;\n"
"  device const half* Vb = V + b * p.Tk * p.Dv;\n"
"  device half* Orow = O + (b * p.Tq + q_row) * p.Dv;\n"
"  if (p.D <= 256u) {\n"
"    for (uint d = tid; d < p.D; d += 64u) s_q[d] = float(Qrow[d]);\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float reg_acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};\n"
"  float m_i = -1.0e30f;\n"
"  float l_i = 0.0f;\n"
"  uint k_limit = p.causal ? min(p.Tk, q_row + 1u) : p.Tk;\n"
"  for (uint j0 = 0u; j0 < k_limit; j0 += 64u) {\n"
"    uint j = j0 + tid;\n"
"    float sc = -1.0e30f;\n"
"    if (j < k_limit) {\n"
"      device const half* Krow = Kb + j * p.D;\n"
"      float dot = 0.0f;\n"
"      if (p.D <= 256u) {\n"
"        for (uint d = 0u; d < p.D; d++) dot += s_q[d] * float(Krow[d]);\n"
"      } else {\n"
"        for (uint d = 0u; d < p.D; d++) dot += float(Qrow[d]) * float(Krow[d]);\n"
"      }\n"
"      sc = dot * p.scale;\n"
"    }\n"
"    s_scores[tid] = sc;\n"
"    s_red[tid] = sc;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint st = 32u; st > 0u; st >>= 1u) {\n"
"      if (tid < st) s_red[tid] = max(s_red[tid], s_red[tid + st]);\n"
"      threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float m_ij = s_red[0];\n"
"    float m_new = (j0 == 0u) ? m_ij : max(m_i, m_ij);\n"
"    float alpha = (j0 == 0u) ? 0.0f : exp(m_i - m_new);\n"
"    float pv = (j < k_limit) ? exp(s_scores[tid] - m_new) : 0.0f;\n"
"    s_scores[tid] = pv;\n"
"    s_red[tid] = pv;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint st = 32u; st > 0u; st >>= 1u) {\n"
"      if (tid < st) s_red[tid] += s_red[tid + st];\n"
"      threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    }\n"
"    float l_new = l_i * alpha + s_red[0];\n"
"    uint blk = min(64u, k_limit - j0);\n"
"    if (p.Dv <= 256u) {\n"
"      for (uint slot = 0u; slot < 4u; slot++) {\n"
"        uint d = tid + slot * 64u;\n"
"        if (d < p.Dv) {\n"
"          float acc = (j0 == 0u) ? 0.0f : (reg_acc[slot] * alpha);\n"
"          for (uint t = 0u; t < blk; t++) acc += s_scores[t] * float(Vb[(j0 + t) * p.Dv + d]);\n"
"          reg_acc[slot] = acc;\n"
"        }\n"
"      }\n"
"    } else {\n"
"      for (uint d = tid; d < p.Dv; d += 64u) {\n"
"        float acc = (j0 == 0u) ? 0.0f : (float(Orow[d]) * alpha);\n"
"        for (uint t = 0u; t < blk; t++) acc += s_scores[t] * float(Vb[(j0 + t) * p.Dv + d]);\n"
"        Orow[d] = half(acc);\n"
"      }\n"
"    }\n"
"    m_i = m_new;\n"
"    l_i = l_new;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  float inv_l = (l_i > 0.0f) ? (1.0f / l_i) : 0.0f;\n"
"  if (p.Dv <= 256u) {\n"
"    for (uint slot = 0u; slot < 4u; slot++) {\n"
"      uint d = tid + slot * 64u;\n"
"      if (d < p.Dv) Orow[d] = half(reg_acc[slot] * inv_l);\n"
"    }\n"
"  } else {\n"
"    for (uint d = tid; d < p.Dv; d += 64u) Orow[d] = half(float(Orow[d]) * inv_l);\n"
"  }\n"
"}\n"
"\n"
"struct QuantGemmParams { uint B; uint M; uint N; uint K; uint group_size; uint num_groups; };\n"
"kernel void hey_matmul_qint8_f32(\n"
"    device const float* X [[buffer(0)]], device const char* Wq [[buffer(1)]],\n"
"    device const half* scales [[buffer(2)]], device float* Y [[buffer(3)]],\n"
"    constant QuantGemmParams& p [[buffer(4)]],\n"
"    uint3 tgid [[threadgroup_position_in_grid]], uint3 lid [[thread_position_in_threadgroup]]) {\n"
"  uint b = tgid.z;\n"
"  uint row = tgid.y * 16u + lid.y;\n"
"  uint col = tgid.x * 16u + lid.x;\n"
"  device const float* Xb = X + b * p.M * p.K;\n"
"  device float* Yb = Y + b * p.M * p.N;\n"
"  threadgroup float As[16][16];\n"
"  threadgroup float Bs[16][16];\n"
"  float acc = 0.0f;\n"
"  for (uint k0 = 0u; k0 < p.K; k0 += 16u) {\n"
"    uint kx = k0 + lid.x;\n"
"    uint ky = k0 + lid.y;\n"
"    As[lid.y][lid.x] = (row < p.M && kx < p.K) ? Xb[row * p.K + kx] : 0.0f;\n"
"    if (ky < p.K && col < p.N) {\n"
"      uint g = col / p.group_size;\n"
"      float sc = float(scales[ky * p.num_groups + g]);\n"
"      Bs[lid.y][lid.x] = float(Wq[ky * p.N + col]) * sc;\n"
"    } else {\n"
"      Bs[lid.y][lid.x] = 0.0f;\n"
"    }\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint k = 0u; k < 16u; k++) acc += As[lid.y][k] * Bs[k][lid.x];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  if (b < p.B && row < p.M && col < p.N) Yb[row * p.N + col] = acc;\n"
"}\n"
"kernel void hey_matmul_qint4_f32(\n"
"    device const float* X [[buffer(0)]], device const uchar* Wq [[buffer(1)]],\n"
"    device const half* scales [[buffer(2)]], device float* Y [[buffer(3)]],\n"
"    constant QuantGemmParams& p [[buffer(4)]],\n"
"    uint3 tgid [[threadgroup_position_in_grid]], uint3 lid [[thread_position_in_threadgroup]]) {\n"
"  uint b = tgid.z;\n"
"  uint row = tgid.y * 16u + lid.y;\n"
"  uint col = tgid.x * 16u + lid.x;\n"
"  device const float* Xb = X + b * p.M * p.K;\n"
"  device float* Yb = Y + b * p.M * p.N;\n"
"  threadgroup float As[16][16];\n"
"  threadgroup float Bs[16][16];\n"
"  float acc = 0.0f;\n"
"  for (uint k0 = 0u; k0 < p.K; k0 += 16u) {\n"
"    uint kx = k0 + lid.x;\n"
"    uint ky = k0 + lid.y;\n"
"    As[lid.y][lid.x] = (row < p.M && kx < p.K) ? Xb[row * p.K + kx] : 0.0f;\n"
"    if (ky < p.K && col < p.N) {\n"
"      uint flat = ky * p.N + col;\n"
"      uchar packed = Wq[flat >> 1u];\n"
"      int nib = ((flat & 1u) == 0u) ? int(packed & 0xFu) : int(packed >> 4u);\n"
"      uint g = col / p.group_size;\n"
"      float sc = float(scales[ky * p.num_groups + g]);\n"
"      Bs[lid.y][lid.x] = float(nib - 8) * sc;\n"
"    } else {\n"
"      Bs[lid.y][lid.x] = 0.0f;\n"
"    }\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint k = 0u; k < 16u; k++) acc += As[lid.y][k] * Bs[k][lid.x];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  if (b < p.B && row < p.M && col < p.N) Yb[row * p.N + col] = acc;\n"
"}\n"
"\n"
"struct DequantParams { ulong rows; ulong cols; ulong num_groups; uint group_size; uint _pad; };\n"
"kernel void hey_dequant_qint8_f32(\n"
"    device const char* Wq [[buffer(0)]], device const half* scales [[buffer(1)]],\n"
"    device float* out [[buffer(2)]], constant DequantParams& p [[buffer(3)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  ulong total = p.rows * p.cols;\n"
"  for (ulong i = ulong(gid); i < total; i += ulong(grid_n)) {\n"
"    ulong r = i / p.cols;\n"
"    ulong c = i - r * p.cols;\n"
"    float sc = float(scales[r * p.num_groups + c / ulong(p.group_size)]);\n"
"    out[i] = float(Wq[i]) * sc;\n"
"  }\n"
"}\n"
"kernel void hey_dequant_qint4_f32(\n"
"    device const uchar* Wq [[buffer(0)]], device const half* scales [[buffer(1)]],\n"
"    device float* out [[buffer(2)]], constant DequantParams& p [[buffer(3)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  ulong total = p.rows * p.cols;\n"
"  for (ulong i = ulong(gid); i < total; i += ulong(grid_n)) {\n"
"    ulong r = i / p.cols;\n"
"    ulong c = i - r * p.cols;\n"
"    uchar packed = Wq[i >> 1ul];\n"
"    int nib = ((i & 1ul) == 0ul) ? int(packed & 0xFu) : int(packed >> 4u);\n"
"    float sc = float(scales[r * p.num_groups + c / ulong(p.group_size)]);\n"
"    out[i] = float(nib - 8) * sc;\n"
"  }\n"
"}\n"
"\n"
"kernel void hey_bf16_to_f32(device const ushort* src [[buffer(0)]], device float* dst [[buffer(1)]],\n"
"                            constant ulong& n [[buffer(2)]],\n"
"                            uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    dst[i] = as_type<float>(uint(src[i]) << 16u);\n"
"  }\n"
"}\n"
"kernel void hey_f32_to_bf16(device const float* src [[buffer(0)]], device ushort* dst [[buffer(1)]],\n"
"                            constant ulong& n [[buffer(2)]],\n"
"                            uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    uint bits = as_type<uint>(src[i]);\n"
"    uint rounding = 0x7FFFu + ((bits >> 16u) & 1u);\n"
"    dst[i] = ushort((bits + rounding) >> 16u);\n"
"  }\n"
"}\n"
"\n"
"struct GemmParams { uint B; uint M; uint N; uint K; };\n"
"kernel void hey_gemm_f32(\n"
"    device const float* A [[buffer(0)]], device const float* B [[buffer(1)]],\n"
"    device float* C [[buffer(2)]], constant GemmParams& p [[buffer(3)]],\n"
"    uint3 tgid [[threadgroup_position_in_grid]], uint3 lid [[thread_position_in_threadgroup]]) {\n"
"  uint b = tgid.z; uint row = tgid.y * 16u + lid.y; uint col = tgid.x * 16u + lid.x;\n"
"  device const float* Ab = A + b * p.M * p.K; device const float* Bb = B + b * p.K * p.N;\n"
"  device float* Cb = C + b * p.M * p.N;\n"
"  threadgroup float As[16][16]; threadgroup float Bs[16][16];\n"
"  float acc = 0.0f;\n"
"  for (uint k0 = 0u; k0 < p.K; k0 += 16u) {\n"
"    As[lid.y][lid.x] = (row < p.M && (k0 + lid.x) < p.K) ? Ab[row * p.K + k0 + lid.x] : 0.0f;\n"
"    Bs[lid.y][lid.x] = ((k0 + lid.y) < p.K && col < p.N) ? Bb[(k0 + lid.y) * p.N + col] : 0.0f;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint k = 0u; k < 16u; k++) acc += As[lid.y][k] * Bs[k][lid.x];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  if (b < p.B && row < p.M && col < p.N) Cb[row * p.N + col] = acc;\n"
"}\n"
"kernel void hey_gemm_f16(\n"
"    device const half* A [[buffer(0)]], device const half* B [[buffer(1)]],\n"
"    device half* C [[buffer(2)]], constant GemmParams& p [[buffer(3)]],\n"
"    uint3 tgid [[threadgroup_position_in_grid]], uint3 lid [[thread_position_in_threadgroup]]) {\n"
"  uint b = tgid.z; uint row = tgid.y * 16u + lid.y; uint col = tgid.x * 16u + lid.x;\n"
"  device const half* Ab = A + b * p.M * p.K; device const half* Bb = B + b * p.K * p.N;\n"
"  device half* Cb = C + b * p.M * p.N;\n"
"  threadgroup float As[16][16]; threadgroup float Bs[16][16];\n"
"  float acc = 0.0f;\n"
"  for (uint k0 = 0u; k0 < p.K; k0 += 16u) {\n"
"    As[lid.y][lid.x] = (row < p.M && (k0 + lid.x) < p.K) ? float(Ab[row * p.K + k0 + lid.x]) : 0.0f;\n"
"    Bs[lid.y][lid.x] = ((k0 + lid.y) < p.K && col < p.N) ? float(Bb[(k0 + lid.y) * p.N + col]) : 0.0f;\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    for (uint k = 0u; k < 16u; k++) acc += As[lid.y][k] * Bs[k][lid.x];\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"  if (b < p.B && row < p.M && col < p.N) Cb[row * p.N + col] = half(acc);\n"
"}\n";

static void *hey_metal_make_pso(void *lib, const char *fn_name) {
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewFnFn)(void *, void *, void *);
  typedef void *(*NewPsoFn)(void *, void *, void *, void **);
  void *ns_name = ((StrFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_nsstring, hey_tb.sel_stringWithUTF8String, fn_name);
  if (!ns_name) return NULL;
  void *fn = ((NewFnFn)hey_tb.objc_msgSend_ptr)(lib, hey_tb.sel_newFunctionWithName, ns_name);
  if (!fn) return NULL;
  void *err = NULL;
  void *pso = ((NewPsoFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_device, hey_tb.sel_newComputePipelineState, fn, &err);
  hey_objc_release(fn);
  return pso;
}

static void hey_metal_shaders_init_impl(void) {
  if (!hey_tb.metal_available || !hey_tb.cls_nsstring || !hey_tb.sel_newLibraryWithSource) return;
  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  void *ns_src = ((StrFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_nsstring, hey_tb.sel_stringWithUTF8String, hey_mtl_shader_src);
  void *err = NULL;
  void *lib = ns_src ? ((NewLibFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_device, hey_tb.sel_newLibraryWithSource, ns_src, NULL, &err) : NULL;
  if (!lib && err) {
    void *sel_ld = hey_tb.sel_registerName("localizedDescription");
    typedef void *(*ObjNoArgFn)(void *, void *);
    typedef const char *(*CstrFn)(void *, void *);
    void *desc = sel_ld ? ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(err, sel_ld) : NULL;
    const char *cstr = desc ? ((CstrFn)hey_tb.objc_msgSend_ptr)(desc, hey_tb.sel_utf8String) : NULL;
    if (cstr) fprintf(stderr, "hey metal shader compile error: %s\n", cstr);
  }
  if (lib) {
    hey_tb.pso_binop_f32 = hey_metal_make_pso(lib, "hey_elem_binop_f32");
    hey_tb.pso_binop_f16 = hey_metal_make_pso(lib, "hey_elem_binop_f16");
    hey_tb.pso_scale_f32 = hey_metal_make_pso(lib, "hey_elem_scale_f32");
    hey_tb.pso_scale_f16 = hey_metal_make_pso(lib, "hey_elem_scale_f16");
    hey_tb.pso_relu_f32 = hey_metal_make_pso(lib, "hey_relu_f32");
    hey_tb.pso_relu_f16 = hey_metal_make_pso(lib, "hey_relu_f16");
    hey_tb.pso_gelu_f32 = hey_metal_make_pso(lib, "hey_gelu_f32");
    hey_tb.pso_gelu_f16 = hey_metal_make_pso(lib, "hey_gelu_f16");
    hey_tb.pso_silu_f32 = hey_metal_make_pso(lib, "hey_silu_f32");
    hey_tb.pso_silu_f16 = hey_metal_make_pso(lib, "hey_silu_f16");
    hey_tb.pso_swiglu_f32 = hey_metal_make_pso(lib, "hey_swiglu_f32");
    hey_tb.pso_swiglu_f16 = hey_metal_make_pso(lib, "hey_swiglu_f16");
    hey_tb.pso_rms_norm_f32 = hey_metal_make_pso(lib, "hey_rms_norm_f32");
    hey_tb.pso_rms_norm_f16 = hey_metal_make_pso(lib, "hey_rms_norm_f16");
    hey_tb.pso_layer_norm_f32 = hey_metal_make_pso(lib, "hey_layer_norm_f32");
    hey_tb.pso_layer_norm_f16 = hey_metal_make_pso(lib, "hey_layer_norm_f16");
    hey_tb.pso_layer_norm_res_f32 = hey_metal_make_pso(lib, "hey_layer_norm_res_f32");
    hey_tb.pso_layer_norm_res_f16 = hey_metal_make_pso(lib, "hey_layer_norm_res_f16");
    hey_tb.pso_softmax_f32 = hey_metal_make_pso(lib, "hey_softmax_f32");
    hey_tb.pso_softmax_f16 = hey_metal_make_pso(lib, "hey_softmax_f16");
    hey_tb.pso_adamw_f32 = hey_metal_make_pso(lib, "hey_adamw_step_f32");
    hey_tb.pso_flash_attn_f32 = hey_metal_make_pso(lib, "hey_flash_attn_f32");
    hey_tb.pso_flash_attn_f16 = hey_metal_make_pso(lib, "hey_flash_attn_f16");
    hey_tb.pso_matmul_qint8_f32 = hey_metal_make_pso(lib, "hey_matmul_qint8_f32");
    hey_tb.pso_matmul_qint4_f32 = hey_metal_make_pso(lib, "hey_matmul_qint4_f32");
    hey_tb.pso_dequant_qint8_f32 = hey_metal_make_pso(lib, "hey_dequant_qint8_f32");
    hey_tb.pso_dequant_qint4_f32 = hey_metal_make_pso(lib, "hey_dequant_qint4_f32");
    hey_tb.pso_bf16_to_f32 = hey_metal_make_pso(lib, "hey_bf16_to_f32");
    hey_tb.pso_f32_to_bf16 = hey_metal_make_pso(lib, "hey_f32_to_bf16");
    hey_tb.pso_gemm_f32 = hey_metal_make_pso(lib, "hey_gemm_f32");
    hey_tb.pso_gemm_f16 = hey_metal_make_pso(lib, "hey_gemm_f16");
    hey_objc_release(lib);
    if (hey_tb.pso_binop_f32 && hey_tb.pso_flash_attn_f32 && hey_tb.pso_matmul_qint4_f32) {
      hey_tb.metal_compute_available = 1;
    }
  }
  if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
}

static inline int hey_metal_shaders_ensure(void) {
  hey_tensor_backends_ensure();
  if (!hey_tb.metal_available) return 0;
  pthread_once(&hey_mtl_shaders_once, hey_metal_shaders_init_impl);
  return hey_tb.metal_compute_available;
}

static const char *hey_mtl_finite_shader_src =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"kernel void hey_check_finite_f32(\n"
"    device const uint* data [[buffer(0)]], device atomic_uint* bad_flag [[buffer(1)]],\n"
"    constant ulong& n [[buffer(2)]], uint gid [[thread_position_in_grid]],\n"
"    uint gsize [[threads_per_grid]], uint s_lane [[thread_index_in_simdgroup]]) {\n"
"  uint bad = 0u;\n"
"  ulong n4 = n >> 2u;\n"
"  device const uint4* d4 = (device const uint4*)data;\n"
"  for (ulong i = (ulong)gid; i < n4; i += (ulong)gsize) {\n"
"    bad |= uint(any((d4[i] & uint4(0x7F800000u)) == uint4(0x7F800000u)));\n"
"  }\n"
"  ulong tail = (n4 << 2u) + (ulong)gid;\n"
"  if (tail < n) bad |= uint((data[tail] & 0x7F800000u) == 0x7F800000u);\n"
"  if (simd_any(bad != 0u) && s_lane == 0u) atomic_store_explicit(bad_flag, 1u, memory_order_relaxed);\n"
"}\n"
"kernel void hey_check_finite_f16(\n"
"    device const ushort* data [[buffer(0)]], device atomic_uint* bad_flag [[buffer(1)]],\n"
"    constant ulong& n [[buffer(2)]], uint gid [[thread_position_in_grid]],\n"
"    uint gsize [[threads_per_grid]], uint s_lane [[thread_index_in_simdgroup]]) {\n"
"  uint bad = 0u;\n"
"  ulong n4 = n >> 2u;\n"
"  device const ushort4* d4 = (device const ushort4*)data;\n"
"  for (ulong i = (ulong)gid; i < n4; i += (ulong)gsize) {\n"
"    bad |= uint(any((d4[i] & ushort4(0x7C00u)) == ushort4(0x7C00u)));\n"
"  }\n"
"  ulong tail = (n4 << 2u) + (ulong)gid;\n"
"  if (tail < n) bad |= uint((data[tail] & 0x7C00u) == 0x7C00u);\n"
"  if (simd_any(bad != 0u) && s_lane == 0u) atomic_store_explicit(bad_flag, 1u, memory_order_relaxed);\n"
"}\n";

static void hey_metal_finite_init_impl(void) {
  if (!hey_tb.metal_available || !hey_tb.cls_nsstring || !hey_tb.sel_newLibraryWithSource) return;
  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  typedef void *(*ObjNoArgFn)(void *, void *);
  void *ns_src = ((StrFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_nsstring, hey_tb.sel_stringWithUTF8String, hey_mtl_finite_shader_src);
  void *err = NULL;
  void *lib = ns_src ? ((NewLibFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_device, hey_tb.sel_newLibraryWithSource, ns_src, NULL, &err) : NULL;
  if (lib) {
    hey_tb.pso_check_finite_f32 = hey_metal_make_pso(lib, "hey_check_finite_f32");
    hey_tb.pso_check_finite_f16 = hey_metal_make_pso(lib, "hey_check_finite_f16");
    hey_objc_release(lib);
  }
  void *fbuf = hey_metal_new_shared_buffer(64u * 64u);
  void *fptr = fbuf ? ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(fbuf, hey_tb.sel_contents) : NULL;
  if (hey_tb.pso_check_finite_f32 && hey_tb.pso_check_finite_f16 && fbuf && fptr) {
    memset(fptr, 0, 64u * 64u);
    hey_tb.mtl_finite_flags_buf = fbuf;
    hey_tb.mtl_finite_flags_ptr = fptr;
    for (int i = 0; i < 64; i++) atomic_init(&hey_tb.mtl_finite_slots_busy[i], 0u);
    hey_tb.metal_finite_available = 1;
  } else if (fbuf) {
    hey_objc_release(fbuf);
  }
  if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
}

static inline int hey_metal_finite_ensure(void) {
  hey_tensor_backends_ensure();
  if (!hey_tb.metal_available) return 0;
  pthread_once(&hey_mtl_finite_once, hey_metal_finite_init_impl);
  return hey_tb.metal_finite_available;
}

static int hey_metal_finite_claim_slot(void) {
  for (int i = 0; i < 64; i++) {
    if (atomic_exchange_explicit(&hey_tb.mtl_finite_slots_busy[i], 1u, memory_order_acquire) == 0u) {
      return i;
    }
  }
  return -1;
}

static inline void hey_metal_finite_release_slot(int slot) {
  if (slot >= 0 && slot < 64) {
    atomic_store_explicit(&hey_tb.mtl_finite_slots_busy[slot], 0u, memory_order_release);
  }
}

static pthread_once_t hey_mtl_reduce_once = PTHREAD_ONCE_INIT;

static const char *hey_mtl_reduce_shader_src =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct ReduceRowParams { ulong rows; ulong cols; uint k; uint _pad; };\n"
"kernel void hey_argmax_rows_f32(\n"
"    device const float* x [[buffer(0)]], device long* out_idx [[buffer(1)]],\n"
"    device atomic_uint* nan_flag [[buffer(2)]], constant ReduceRowParams& p [[buffer(3)]],\n"
"    uint tgid [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  ulong row = ulong(tgid);\n"
"  if (row >= p.rows) return;\n"
"  device const float* xr = x + row * p.cols;\n"
"  threadgroup float s_val[256];\n"
"  threadgroup ulong s_idx[256];\n"
"  const ulong NONE = 0xFFFFFFFFFFFFFFFFUL;\n"
"  float best_v = -INFINITY;\n"
"  ulong best_i = NONE;\n"
"  uint saw_nan = 0u;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256UL) {\n"
"    float v = xr[c];\n"
"    if (isnan(v)) { saw_nan = 1u; }\n"
"    else if (best_i == NONE || v > best_v || (v == best_v && c < best_i)) { best_v = v; best_i = c; }\n"
"  }\n"
"  if (saw_nan != 0u) atomic_store_explicit(nan_flag, 1u, memory_order_relaxed);\n"
"  s_val[tid] = best_v;\n"
"  s_idx[tid] = best_i;\n"
"  for (uint stride = 128u; stride > 0u; stride >>= 1u) {\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    if (tid < stride) {\n"
"      ulong oi = s_idx[tid + stride];\n"
"      float ov = s_val[tid + stride];\n"
"      ulong ci = s_idx[tid];\n"
"      float cv = s_val[tid];\n"
"      if (oi != NONE && (ci == NONE || ov > cv || (ov == cv && oi < ci))) {\n"
"        s_val[tid] = ov; s_idx[tid] = oi;\n"
"      }\n"
"    }\n"
"  }\n"
"  if (tid == 0u) out_idx[row] = long(s_idx[0]);\n"
"}\n"
"kernel void hey_argmax_rows_f16(\n"
"    device const half* x [[buffer(0)]], device long* out_idx [[buffer(1)]],\n"
"    device atomic_uint* nan_flag [[buffer(2)]], constant ReduceRowParams& p [[buffer(3)]],\n"
"    uint tgid [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  ulong row = ulong(tgid);\n"
"  if (row >= p.rows) return;\n"
"  device const half* xr = x + row * p.cols;\n"
"  threadgroup float s_val[256];\n"
"  threadgroup ulong s_idx[256];\n"
"  const ulong NONE = 0xFFFFFFFFFFFFFFFFUL;\n"
"  float best_v = -INFINITY;\n"
"  ulong best_i = NONE;\n"
"  uint saw_nan = 0u;\n"
"  for (ulong c = ulong(tid); c < p.cols; c += 256UL) {\n"
"    float v = float(xr[c]);\n"
"    if (isnan(v)) { saw_nan = 1u; }\n"
"    else if (best_i == NONE || v > best_v || (v == best_v && c < best_i)) { best_v = v; best_i = c; }\n"
"  }\n"
"  if (saw_nan != 0u) atomic_store_explicit(nan_flag, 1u, memory_order_relaxed);\n"
"  s_val[tid] = best_v;\n"
"  s_idx[tid] = best_i;\n"
"  for (uint stride = 128u; stride > 0u; stride >>= 1u) {\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"    if (tid < stride) {\n"
"      ulong oi = s_idx[tid + stride];\n"
"      float ov = s_val[tid + stride];\n"
"      ulong ci = s_idx[tid];\n"
"      float cv = s_val[tid];\n"
"      if (oi != NONE && (ci == NONE || ov > cv || (ov == cv && oi < ci))) {\n"
"        s_val[tid] = ov; s_idx[tid] = oi;\n"
"      }\n"
"    }\n"
"  }\n"
"  if (tid == 0u) out_idx[row] = long(s_idx[0]);\n"
"}\n"
"kernel void hey_top_k_rows_f32(\n"
"    device const float* x [[buffer(0)]], device long* out_idx [[buffer(1)]],\n"
"    device float* out_val [[buffer(2)]], device atomic_uint* nan_flag [[buffer(3)]],\n"
"    constant ReduceRowParams& p [[buffer(4)]],\n"
"    uint tgid [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  ulong row = ulong(tgid);\n"
"  if (row >= p.rows) return;\n"
"  device const float* xr = x + row * p.cols;\n"
"  threadgroup float s_val[256];\n"
"  threadgroup ulong s_idx[256];\n"
"  threadgroup ulong picked[32];\n"
"  const ulong NONE = 0xFFFFFFFFFFFFFFFFUL;\n"
"  uint saw_nan = 0u;\n"
"  for (uint pass = 0u; pass < p.k; pass++) {\n"
"    float best_v = -INFINITY;\n"
"    ulong best_i = NONE;\n"
"    for (ulong c = ulong(tid); c < p.cols; c += 256UL) {\n"
"      float v = xr[c];\n"
"      if (pass == 0u && isnan(v)) { saw_nan = 1u; continue; }\n"
"      bool skip = false;\n"
"      for (uint j = 0u; j < pass; j++) { if (picked[j] == c) { skip = true; break; } }\n"
"      if (skip) continue;\n"
"      if (best_i == NONE || v > best_v || (v == best_v && c < best_i)) { best_v = v; best_i = c; }\n"
"    }\n"
"    if (pass == 0u && saw_nan != 0u) atomic_store_explicit(nan_flag, 1u, memory_order_relaxed);\n"
"    s_val[tid] = best_v;\n"
"    s_idx[tid] = best_i;\n"
"    for (uint stride = 128u; stride > 0u; stride >>= 1u) {\n"
"      threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"      if (tid < stride) {\n"
"        ulong oi = s_idx[tid + stride];\n"
"        float ov = s_val[tid + stride];\n"
"        ulong ci = s_idx[tid];\n"
"        float cv = s_val[tid];\n"
"        if (oi != NONE && (ci == NONE || ov > cv || (ov == cv && oi < ci))) {\n"
"          s_val[tid] = ov; s_idx[tid] = oi;\n"
"        }\n"
"      }\n"
"    }\n"
"    if (tid == 0u) {\n"
"      picked[pass] = s_idx[0];\n"
"      out_idx[row * ulong(p.k) + ulong(pass)] = long(s_idx[0]);\n"
"      out_val[row * ulong(p.k) + ulong(pass)] = s_val[0];\n"
"    }\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"}\n"
"kernel void hey_top_k_rows_f16(\n"
"    device const half* x [[buffer(0)]], device long* out_idx [[buffer(1)]],\n"
"    device half* out_val [[buffer(2)]], device atomic_uint* nan_flag [[buffer(3)]],\n"
"    constant ReduceRowParams& p [[buffer(4)]],\n"
"    uint tgid [[threadgroup_position_in_grid]], uint tid [[thread_index_in_threadgroup]]) {\n"
"  ulong row = ulong(tgid);\n"
"  if (row >= p.rows) return;\n"
"  device const half* xr = x + row * p.cols;\n"
"  threadgroup float s_val[256];\n"
"  threadgroup ulong s_idx[256];\n"
"  threadgroup ulong picked[32];\n"
"  const ulong NONE = 0xFFFFFFFFFFFFFFFFUL;\n"
"  uint saw_nan = 0u;\n"
"  for (uint pass = 0u; pass < p.k; pass++) {\n"
"    float best_v = -INFINITY;\n"
"    ulong best_i = NONE;\n"
"    for (ulong c = ulong(tid); c < p.cols; c += 256UL) {\n"
"      float v = float(xr[c]);\n"
"      if (pass == 0u && isnan(v)) { saw_nan = 1u; continue; }\n"
"      bool skip = false;\n"
"      for (uint j = 0u; j < pass; j++) { if (picked[j] == c) { skip = true; break; } }\n"
"      if (skip) continue;\n"
"      if (best_i == NONE || v > best_v || (v == best_v && c < best_i)) { best_v = v; best_i = c; }\n"
"    }\n"
"    if (pass == 0u && saw_nan != 0u) atomic_store_explicit(nan_flag, 1u, memory_order_relaxed);\n"
"    s_val[tid] = best_v;\n"
"    s_idx[tid] = best_i;\n"
"    for (uint stride = 128u; stride > 0u; stride >>= 1u) {\n"
"      threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"      if (tid < stride) {\n"
"        ulong oi = s_idx[tid + stride];\n"
"        float ov = s_val[tid + stride];\n"
"        ulong ci = s_idx[tid];\n"
"        float cv = s_val[tid];\n"
"        if (oi != NONE && (ci == NONE || ov > cv || (ov == cv && oi < ci))) {\n"
"          s_val[tid] = ov; s_idx[tid] = oi;\n"
"        }\n"
"      }\n"
"    }\n"
"    if (tid == 0u) {\n"
"      picked[pass] = s_idx[0];\n"
"      out_idx[row * ulong(p.k) + ulong(pass)] = long(s_idx[0]);\n"
"      out_val[row * ulong(p.k) + ulong(pass)] = half(s_val[0]);\n"
"    }\n"
"    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
"  }\n"
"}\n";

static void hey_metal_reduce_init_impl(void) {
  if (!hey_tb.metal_available || !hey_tb.cls_nsstring || !hey_tb.sel_newLibraryWithSource) return;
  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  void *ns_src = ((StrFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_nsstring, hey_tb.sel_stringWithUTF8String, hey_mtl_reduce_shader_src);
  void *err = NULL;
  void *lib = ns_src ? ((NewLibFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_device, hey_tb.sel_newLibraryWithSource, ns_src, NULL, &err) : NULL;
  if (lib) {
    hey_tb.pso_argmax_rows_f32 = hey_metal_make_pso(lib, "hey_argmax_rows_f32");
    hey_tb.pso_argmax_rows_f16 = hey_metal_make_pso(lib, "hey_argmax_rows_f16");
    hey_tb.pso_top_k_rows_f32 = hey_metal_make_pso(lib, "hey_top_k_rows_f32");
    hey_tb.pso_top_k_rows_f16 = hey_metal_make_pso(lib, "hey_top_k_rows_f16");
    hey_objc_release(lib);
    if (hey_tb.pso_argmax_rows_f32 && hey_tb.pso_argmax_rows_f16 &&
        hey_tb.pso_top_k_rows_f32 && hey_tb.pso_top_k_rows_f16) {
      hey_tb.metal_reduce_available = 1;
    }
  }
  if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
}

static inline int hey_metal_reduce_ensure(void) {
  hey_tensor_backends_ensure();
  if (!hey_tb.metal_available) return 0;
  pthread_once(&hey_mtl_reduce_once, hey_metal_reduce_init_impl);
  return hey_tb.metal_reduce_available && hey_metal_finite_ensure();
}

typedef struct HeyMtlReleaseList {
  void **items;
  size_t count;
  size_t cap;
} HeyMtlReleaseList;

static void hey_mtl_release_list_push(HeyMtlReleaseList *list, void *obj) {
  if (!list || !obj) return;
  if (list->count == list->cap) {
    size_t ncap = list->cap ? list->cap * 2u : 32u;
    list->items = (void **)hey_xrealloc(list->items, ncap * sizeof(void *));
    list->cap = ncap;
  }
  list->items[list->count++] = obj;
}

static void hey_mtl_release_list_drain(HeyMtlReleaseList *list) {
  if (!list) return;
  for (size_t i = 0; i < list->count; i++) hey_objc_release(list->items[i]);
  free(list->items);
  list->items = NULL;
  list->count = 0;
  list->cap = 0;
}

/* Obtain a Metal buffer view of a contiguous HeyTensor (zero-copy when already Unified Memory). */
static void *hey_metal_tensor_buffer(const HeyTensor *t, HeyMtlReleaseList *rlist, size_t *offset_bytes_out) {
  if (offset_bytes_out) *offset_bytes_out = 0;
  if (t->storage->is_metal_shared && t->storage->mtl_buffer) {
    if (offset_bytes_out && t->offset > 0) {
      *offset_bytes_out = t->offset * hey_tensor_dtype_size(t->dtype);
    }
    return t->storage->mtl_buffer;
  }
  typedef void *(*ObjNoArgFn)(void *, void *);
  size_t blen = t->storage->byte_len > 0 ? t->storage->byte_len : 64u;
  void *buf = hey_metal_new_shared_buffer(blen);
  if (!buf) return NULL;
  void *ptr = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(buf, hey_tb.sel_contents);
  if (t->storage->byte_len > 0) memcpy(ptr, t->storage->data, t->storage->byte_len);
  if (offset_bytes_out && t->offset > 0) *offset_bytes_out = t->offset * hey_tensor_dtype_size(t->dtype);
  hey_mtl_release_list_push(rlist, buf);
  return buf;
}

static void *hey_metal_qscales_buffer(const HeyTensor *t, HeyMtlReleaseList *rlist) {
  if (t->storage->q_scales_metal_shared && t->storage->q_scales_mtl_buffer) {
    return t->storage->q_scales_mtl_buffer;
  }
  typedef void *(*ObjNoArgFn)(void *, void *);
  size_t blen = t->storage->q_scales_byte_len > 0 ? t->storage->q_scales_byte_len : 64u;
  void *buf = hey_metal_new_shared_buffer(blen);
  if (!buf) return NULL;
  void *ptr = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(buf, hey_tb.sel_contents);
  if (t->storage->q_scales_byte_len > 0) memcpy(ptr, t->storage->q_scales, t->storage->q_scales_byte_len);
  hey_mtl_release_list_push(rlist, buf);
  return buf;
}

static void hey_metal_encode_1d_dispatch(void *cb, void *pso, size_t n_threads,
                                         void *const *bufs, const size_t *offsets, size_t n_bufs,
                                         const void *bytes, size_t bytes_len, size_t bytes_idx) {
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*SetPsoFn)(void *, void *, void *);
  typedef void (*SetBufFn)(void *, void *, void *, size_t, size_t);
  typedef void (*SetBytesFn)(void *, void *, const void *, size_t, size_t);
  typedef void (*DispatchFn)(void *, void *, HeyMtlSize, HeyMtlSize);
  typedef void (*VoidNoArgFn)(void *, void *);
  void *enc = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_computeCommandEncoder);
  ((SetPsoFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_setComputePipelineState, pso);
  for (size_t i = 0; i < n_bufs; i++) {
    ((SetBufFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_setBufferOffsetAtIndex, bufs[i], offsets ? offsets[i] : 0u, i);
  }
  if (bytes && bytes_len > 0) {
    ((SetBytesFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_setBytesLengthAtIndex, bytes, bytes_len, bytes_idx);
  }
  size_t max_grid = ((size_t)UINT32_MAX) & ~(size_t)255u;
  size_t dispatch_n = n_threads > max_grid ? max_grid : n_threads;
  size_t tg = dispatch_n < 256u ? dispatch_n : 256u;
  if (tg == 0u) tg = 1u;
  HeyMtlSize grid = { dispatch_n, 1u, 1u };
  HeyMtlSize tgsz = { tg, 1u, 1u };
  ((DispatchFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_dispatchThreads, grid, tgsz);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_endEncoding);
}

static void hey_metal_encode_tg_dispatch(void *cb, void *pso, HeyMtlSize grid_tg, HeyMtlSize tg_size,
                                         void *const *bufs, const size_t *offsets, size_t n_bufs,
                                         const void *bytes, size_t bytes_len, size_t bytes_idx) {
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*SetPsoFn)(void *, void *, void *);
  typedef void (*SetBufFn)(void *, void *, void *, size_t, size_t);
  typedef void (*SetBytesFn)(void *, void *, const void *, size_t, size_t);
  typedef void (*DispatchFn)(void *, void *, HeyMtlSize, HeyMtlSize);
  typedef void (*VoidNoArgFn)(void *, void *);
  void *enc = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_computeCommandEncoder);
  ((SetPsoFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_setComputePipelineState, pso);
  for (size_t i = 0; i < n_bufs; i++) {
    ((SetBufFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_setBufferOffsetAtIndex, bufs[i], offsets ? offsets[i] : 0u, i);
  }
  if (bytes && bytes_len > 0) {
    ((SetBytesFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_setBytesLengthAtIndex, bytes, bytes_len, bytes_idx);
  }
  ((DispatchFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_dispatchThreadgroups, grid_tg, tg_size);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(enc, hey_tb.sel_endEncoding);
}

/* Apple Metal 4 + MPS Unified Memory Batched/2D Float32 & Float16 GEMM.
 * Supports pipelining (repeats > 1 in 1 command buffer) and encoding into an existing_cb! */
static int hey_metal_mps_gemm_ex(uint8_t dtype, size_t batch, size_t M, size_t N, size_t K,
                                 int transA, int transB, double alpha,
                                 const void *A_ptr, void *A_mtl,
                                 const void *B_ptr, void *B_mtl,
                                 void *C_ptr, void *C_mtl,
                                 size_t repeats, void *existing_cb, HeyMtlReleaseList *ext_rlist,
                                 int *gpu_finite_status_out) {
  if (!hey_tb.metal_available || batch == 0 || M == 0 || N == 0 || K == 0) return 0;
  if (dtype != HEY_TENSOR_F32 && dtype != HEY_TENSOR_F16) return 0;
  if (repeats == 0) repeats = 1;

  uint32_t mps_dtype = (dtype == HEY_TENSOR_F16) ? HEY_MPS_DATA_TYPE_FLOAT16 : HEY_MPS_DATA_TYPE_FLOAT32;
  size_t esize = (dtype == HEY_TENSOR_F16) ? sizeof(uint16_t) : sizeof(float);

  typedef size_t (*RowBytesFn)(void *, void *, size_t, uint32_t);
  typedef void *(*Desc2DFn)(void *, void *, size_t, size_t, size_t, uint32_t);
  typedef void *(*Desc3DFn)(void *, void *, size_t, size_t, size_t, size_t, size_t, uint32_t);
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*VoidNoArgFn)(void *, void *);
  typedef void *(*InitMatFn)(void *, void *, void *, void *);
  typedef void *(*InitMatmulFn)(void *, void *, void *, HeyObjcBool, HeyObjcBool, size_t, size_t, size_t, double, double);
  typedef void (*SetBatchFn)(void *, void *, size_t);
  typedef void (*EncodeMatmulFn)(void *, void *, void *, void *, void *, void *);

  void *pool = existing_cb ? NULL : (hey_tb.pool_push ? hey_tb.pool_push() : NULL);
  int ok = 0;

  size_t a_rows = transA ? K : M;
  size_t a_cols = transA ? M : K;
  size_t b_rows = transB ? N : K;
  size_t b_cols = transB ? K : N;

  size_t a_rb = ((RowBytesFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_rowBytesForColumnsDataType, a_cols, mps_dtype);
  size_t b_rb = ((RowBytesFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_rowBytesForColumnsDataType, b_cols, mps_dtype);
  size_t c_rb = ((RowBytesFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_rowBytesForColumnsDataType, N, mps_dtype);

  size_t a_tight_rb = a_cols * esize;
  size_t b_tight_rb = b_cols * esize;
  size_t c_tight_rb = N * esize;

  int a_zero_copy = (A_mtl != NULL && a_rb == a_tight_rb);
  int b_zero_copy = (B_mtl != NULL && b_rb == b_tight_rb);
  int c_zero_copy = (C_mtl != NULL && c_rb == c_tight_rb);

  /* When encoding into a shared graph command buffer without host readback, C must be zero-copy! */
  if (existing_cb && !c_zero_copy) return 0;

  void *bufA = a_zero_copy ? A_mtl : NULL;
  void *bufB = b_zero_copy ? B_mtl : NULL;
  void *bufC = c_zero_copy ? C_mtl : NULL;

  size_t a_mat_bytes = a_rows * a_rb;
  size_t b_mat_bytes = b_rows * b_rb;
  size_t c_mat_bytes = M * c_rb;
  double conv_us = 0.0;
  double setup_us = 0.0;
  double sync_us = 0.0;
  double t_stage0 = existing_cb ? 0.0 : hey_tensor_now_us();

  if (!a_zero_copy) {
    if (existing_cb && !A_ptr) return 0;
    if (a_mat_bytes > 0u && batch > SIZE_MAX / a_mat_bytes) goto cleanup;
    bufA = hey_metal_new_shared_buffer(batch * a_mat_bytes);
    if (!bufA) goto cleanup;
    char *dst = (char *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bufA, hey_tb.sel_contents);
    for (size_t b = 0; b < batch; b++) {
      const char *src_m = (const char *)A_ptr + b * a_rows * a_tight_rb;
      char *dst_m = dst + b * a_mat_bytes;
      if (a_rb == a_tight_rb) {
        memcpy(dst_m, src_m, a_mat_bytes);
      } else {
        for (size_t r = 0; r < a_rows; r++) memcpy(dst_m + r * a_rb, src_m + r * a_tight_rb, a_tight_rb);
      }
    }
  }
  if (!b_zero_copy) {
    if (existing_cb && !B_ptr) goto cleanup;
    if (b_mat_bytes > 0u && batch > SIZE_MAX / b_mat_bytes) goto cleanup;
    bufB = hey_metal_new_shared_buffer(batch * b_mat_bytes);
    if (!bufB) goto cleanup;
    char *dst = (char *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bufB, hey_tb.sel_contents);
    for (size_t b = 0; b < batch; b++) {
      const char *src_m = (const char *)B_ptr + b * b_rows * b_tight_rb;
      char *dst_m = dst + b * b_mat_bytes;
      if (b_rb == b_tight_rb) {
        memcpy(dst_m, src_m, b_mat_bytes);
      } else {
        for (size_t r = 0; r < b_rows; r++) memcpy(dst_m + r * b_rb, src_m + r * b_tight_rb, b_tight_rb);
      }
    }
  }
  if (!c_zero_copy) {
    if (c_mat_bytes > 0u && batch > SIZE_MAX / c_mat_bytes) goto cleanup;
    bufC = hey_metal_new_shared_buffer(batch * c_mat_bytes);
    if (!bufC) goto cleanup;
  }
  double t_setup0 = existing_cb ? 0.0 : hey_tensor_now_us();
  if (!existing_cb && (!a_zero_copy || !b_zero_copy || !c_zero_copy)) {
    conv_us += (t_setup0 - t_stage0);
  }

  void *descA = (batch == 1)
    ? ((Desc2DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor2D, a_rows, a_cols, a_rb, mps_dtype)
    : ((Desc3DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor3D, a_rows, a_cols, batch, a_rb, a_mat_bytes, mps_dtype);
  void *descB = (batch == 1)
    ? ((Desc2DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor2D, b_rows, b_cols, b_rb, mps_dtype)
    : ((Desc3DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor3D, b_rows, b_cols, batch, b_rb, b_mat_bytes, mps_dtype);
  void *descC = (batch == 1)
    ? ((Desc2DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor2D, M, N, c_rb, mps_dtype)
    : ((Desc3DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor3D, M, N, batch, c_rb, c_mat_bytes, mps_dtype);

  void *matA = ((InitMatFn)hey_tb.objc_msgSend_ptr)(((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_matrix, hey_tb.sel_alloc), hey_tb.sel_initWithBufferDescriptor, bufA, descA);
  void *matB = ((InitMatFn)hey_tb.objc_msgSend_ptr)(((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_matrix, hey_tb.sel_alloc), hey_tb.sel_initWithBufferDescriptor, bufB, descB);
  void *matC = ((InitMatFn)hey_tb.objc_msgSend_ptr)(((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_matrix, hey_tb.sel_alloc), hey_tb.sel_initWithBufferDescriptor, bufC, descC);

  void *mm = ((InitMatmulFn)hey_tb.objc_msgSend_ptr)(
      ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_matmul, hey_tb.sel_alloc),
      hey_tb.sel_initMatmul, hey_tb.mtl_device,
      (HeyObjcBool)(transA ? 1 : 0), (HeyObjcBool)(transB ? 1 : 0),
      M, N, K, alpha, 0.0);
  if (batch > 1) {
    ((SetBatchFn)hey_tb.objc_msgSend_ptr)(mm, hey_tb.sel_setBatchSize, batch);
  }

  void *cb = existing_cb ? existing_cb : ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
  for (size_t rep = 0; rep < repeats; rep++) {
    ((EncodeMatmulFn)hey_tb.objc_msgSend_ptr)(mm, hey_tb.sel_encodeMatmul, cb, matA, matB, matC);
  }

  int finite_slot = -1;
  if (!existing_cb && gpu_finite_status_out && c_zero_copy && (batch * M * N) >= 16384u && hey_metal_finite_ensure()) {
    finite_slot = hey_metal_finite_claim_slot();
    if (finite_slot >= 0) {
      uint32_t *slot_ptr = (uint32_t *)((char *)hey_tb.mtl_finite_flags_ptr + (size_t)finite_slot * 64u);
      *slot_ptr = 0u;
      uint64_t total_elems = (uint64_t)(batch * M * N);
      size_t n4 = (size_t)((total_elems + 3u) >> 2u);
      size_t dispatch_n = ((n4 + 255u) / 256u) * 256u;
      if (dispatch_n < 256u) dispatch_n = 256u;
      if (dispatch_n > 65536u) dispatch_n = 65536u;
      void *fbufs[2] = { bufC, hey_tb.mtl_finite_flags_buf };
      size_t foffs[2] = { 0u, (size_t)finite_slot * 64u };
      void *fpso = (dtype == HEY_TENSOR_F16) ? hey_tb.pso_check_finite_f16 : hey_tb.pso_check_finite_f32;
      hey_metal_encode_1d_dispatch(cb, fpso, dispatch_n, fbufs, foffs, 2u, &total_elems, sizeof(total_elems), 2u);
    }
  }

  if (existing_cb) {
    if (ext_rlist) {
      hey_mtl_release_list_push(ext_rlist, mm);
      hey_mtl_release_list_push(ext_rlist, matC);
      hey_mtl_release_list_push(ext_rlist, matB);
      hey_mtl_release_list_push(ext_rlist, matA);
      if (!a_zero_copy && bufA) hey_mtl_release_list_push(ext_rlist, bufA);
      if (!b_zero_copy && bufB) hey_mtl_release_list_push(ext_rlist, bufB);
    } else {
      hey_objc_release(mm);
      hey_objc_release(matC);
      hey_objc_release(matB);
      hey_objc_release(matA);
      if (!a_zero_copy && bufA) hey_objc_release(bufA);
      if (!b_zero_copy && bufB) hey_objc_release(bufB);
    }
    return 1;
  }

  double t_sync0 = hey_tensor_now_us();
  setup_us = t_sync0 - t_setup0;
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_commit);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_waitUntilCompleted);
  double t_sync1 = hey_tensor_now_us();
  sync_us = t_sync1 - t_sync0;

  void *err = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_error);
  if (!err) {
    if (!c_zero_copy) {
      double t_rb0 = hey_tensor_now_us();
      const char *src = (const char *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bufC, hey_tb.sel_contents);
      for (size_t b = 0; b < batch; b++) {
        const char *src_m = src + b * c_mat_bytes;
        char *dst_m = (char *)C_ptr + b * M * c_tight_rb;
        if (c_rb == c_tight_rb) {
          memcpy(dst_m, src_m, c_mat_bytes);
        } else {
          for (size_t r = 0; r < M; r++) memcpy(dst_m + r * c_tight_rb, src_m + r * c_rb, c_tight_rb);
        }
      }
      conv_us += (hey_tensor_now_us() - t_rb0);
    }
    hey_tensor_last_setup_us += setup_us;
    hey_tensor_last_convert_us += conv_us;
    hey_tensor_last_sync_us += sync_us;
    if (finite_slot >= 0 && gpu_finite_status_out) {
      const volatile uint32_t *slot_ptr = (const volatile uint32_t *)((const char *)hey_tb.mtl_finite_flags_ptr + (size_t)finite_slot * 64u);
      *gpu_finite_status_out = (*slot_ptr == 0u) ? 1 : -1;
    }
    ok = 1;
  }
  hey_metal_finite_release_slot(finite_slot);

  hey_objc_release(mm);
  hey_objc_release(matC);
  hey_objc_release(matB);
  hey_objc_release(matA);

cleanup:
  if (!c_zero_copy && bufC) hey_objc_release(bufC);
  if (!b_zero_copy && bufB) hey_objc_release(bufB);
  if (!a_zero_copy && bufA) hey_objc_release(bufA);
  if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
  return ok;
}

/* Single-command-buffer GPU BF16 GEMM: bf16_to_f32(A,B) -> MPS f32 GEMM -> f32_to_bf16(C). */
static int hey_metal_bf16_gemm(size_t batch, size_t M, size_t N, size_t K,
                               int transA, int transB, double alpha,
                               const HeyTensor *ua, const HeyTensor *ub, HeyTensor *out,
                               size_t repeats) {
  if (!hey_metal_shaders_ensure() || !hey_tb.pso_bf16_to_f32 || !hey_tb.pso_f32_to_bf16) return 0;
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*VoidNoArgFn)(void *, void *);

  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  HeyMtlReleaseList rlist = {NULL, 0, 0};
  int ok = 0;

  size_t na = batch * M * K;
  size_t nb = batch * K * N;
  size_t nc = batch * M * N;
  size_t offA = 0, offB = 0, offC = 0;
  double t_bf_setup0 = hey_tensor_now_us();
  void *bufA_bf = hey_metal_tensor_buffer(ua, &rlist, &offA);
  void *bufB_bf = hey_metal_tensor_buffer(ub, &rlist, &offB);
  void *bufC_bf = hey_metal_tensor_buffer(out, &rlist, &offC);
  void *bufA_f32 = (na <= SIZE_MAX / sizeof(float)) ? hey_metal_new_shared_buffer(na * sizeof(float)) : NULL;
  void *bufB_f32 = (nb <= SIZE_MAX / sizeof(float)) ? hey_metal_new_shared_buffer(nb * sizeof(float)) : NULL;
  void *bufC_f32 = (nc <= SIZE_MAX / sizeof(float)) ? hey_metal_new_shared_buffer(nc * sizeof(float)) : NULL;
  if (!bufA_bf || !bufB_bf || !bufC_bf || !bufA_f32 || !bufB_f32 || !bufC_f32) goto done;
  hey_mtl_release_list_push(&rlist, bufA_f32);
  hey_mtl_release_list_push(&rlist, bufB_f32);
  hey_mtl_release_list_push(&rlist, bufC_f32);

  void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
  uint64_t ua_n = (uint64_t)na, ub_n = (uint64_t)nb, uc_n = (uint64_t)nc;
  void *ba_pair[2] = { bufA_bf, bufA_f32 };
  size_t oa_pair[2] = { offA, 0u };
  hey_metal_encode_1d_dispatch(cb, hey_tb.pso_bf16_to_f32, na, ba_pair, oa_pair, 2u, &ua_n, sizeof(ua_n), 2u);
  void *bb_pair[2] = { bufB_bf, bufB_f32 };
  size_t ob_pair[2] = { offB, 0u };
  hey_metal_encode_1d_dispatch(cb, hey_tb.pso_bf16_to_f32, nb, bb_pair, ob_pair, 2u, &ub_n, sizeof(ub_n), 2u);

  if (!hey_metal_mps_gemm_ex(HEY_TENSOR_F32, batch, M, N, K, transA, transB, alpha,
                             NULL, bufA_f32, NULL, bufB_f32, NULL, bufC_f32,
                             repeats, cb, &rlist, NULL)) {
    /* Non-MPS-aligned rowBytes: run tiled Metal 4 compute GEMM inside the same command buffer! */
    if (transA || transB || !hey_tb.pso_gemm_f32) goto done;
    typedef struct { uint32_t B; uint32_t M; uint32_t N; uint32_t K; } HeyMtlGemmParams;
    HeyMtlGemmParams gp = { (uint32_t)batch, (uint32_t)M, (uint32_t)N, (uint32_t)K };
    void *gbufs[3] = { bufA_f32, bufB_f32, bufC_f32 };
    HeyMtlSize gtg = { (N + 15u) / 16u, (M + 15u) / 16u, batch };
    HeyMtlSize tgs = { 16u, 16u, 1u };
    for (size_t rep = 0; rep < repeats; rep++) {
      hey_metal_encode_tg_dispatch(cb, hey_tb.pso_gemm_f32, gtg, tgs, gbufs, NULL, 3u, &gp, sizeof(gp), 3u);
    }
  }

  void *bc_pair[2] = { bufC_f32, bufC_bf };
  size_t oc_pair[2] = { 0u, offC };
  hey_metal_encode_1d_dispatch(cb, hey_tb.pso_f32_to_bf16, nc, bc_pair, oc_pair, 2u, &uc_n, sizeof(uc_n), 2u);

  double t_bf_sync0 = hey_tensor_now_us();
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_commit);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_waitUntilCompleted);
  double t_bf_sync1 = hey_tensor_now_us();
  if (!((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_error)) {
    double rb_us = 0.0;
    if (!out->storage->is_metal_shared) {
      double t_rb0 = hey_tensor_now_us();
      const void *src = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bufC_bf, hey_tb.sel_contents);
      memcpy(out->storage->data, src, out->storage->byte_len);
      rb_us = hey_tensor_now_us() - t_rb0;
    }
    hey_tensor_last_setup_us += (t_bf_sync0 - t_bf_setup0);
    hey_tensor_last_convert_us += rb_us;
    hey_tensor_last_sync_us += (t_bf_sync1 - t_bf_sync0);
    ok = 1;
  }

done:
  hey_mtl_release_list_drain(&rlist);
  if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
  return ok;
}

static int hey_metal_mps_softmax_f32(size_t rows, size_t cols, const float *in_ptr, void *in_mtl, float *out_ptr, void *out_mtl) {
  if (!hey_tb.metal_available || !hey_tb.cls_mps_softmax || rows == 0 || cols == 0) return 0;

  typedef size_t (*RowBytesFn)(void *, void *, size_t, uint32_t);
  typedef void *(*Desc2DFn)(void *, void *, size_t, size_t, size_t, uint32_t);
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*VoidNoArgFn)(void *, void *);
  typedef void *(*InitMatFn)(void *, void *, void *, void *);
  typedef void *(*InitDevFn)(void *, void *, void *);
  typedef void (*EncodeSmFn)(void *, void *, void *, void *, void *);

  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  int ok = 0;

  size_t rb = ((RowBytesFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_rowBytesForColumnsDataType, cols, HEY_MPS_DATA_TYPE_FLOAT32);
  size_t tight_rb = cols * sizeof(float);
  int in_zc = (in_mtl != NULL && rb == tight_rb);
  int out_zc = (out_mtl != NULL && rb == tight_rb);
  if (rb > 0u && rows > SIZE_MAX / rb) goto cleanup;
  size_t bytes = rows * rb;

  void *bufIn = in_zc ? in_mtl : NULL;
  void *bufOut = out_zc ? out_mtl : NULL;
  if (!in_zc) {
    bufIn = hey_metal_new_shared_buffer(bytes);
    if (!bufIn) goto cleanup;
    char *dst = (char *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bufIn, hey_tb.sel_contents);
    if (rb == tight_rb) {
      memcpy(dst, in_ptr, bytes);
    } else {
      for (size_t r = 0; r < rows; r++) memcpy(dst + r * rb, (const char *)in_ptr + r * tight_rb, tight_rb);
    }
  }
  if (!out_zc) {
    bufOut = hey_metal_new_shared_buffer(bytes);
    if (!bufOut) goto cleanup;
  }

  void *desc = ((Desc2DFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_desc, hey_tb.sel_matrixDescriptor2D, rows, cols, rb, HEY_MPS_DATA_TYPE_FLOAT32);
  void *matIn = ((InitMatFn)hey_tb.objc_msgSend_ptr)(((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_matrix, hey_tb.sel_alloc), hey_tb.sel_initWithBufferDescriptor, bufIn, desc);
  void *matOut = ((InitMatFn)hey_tb.objc_msgSend_ptr)(((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_matrix, hey_tb.sel_alloc), hey_tb.sel_initWithBufferDescriptor, bufOut, desc);
  void *sm = ((InitDevFn)hey_tb.objc_msgSend_ptr)(((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.cls_mps_softmax, hey_tb.sel_alloc), hey_tb.sel_initWithDevice, hey_tb.mtl_device);

  void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
  ((EncodeSmFn)hey_tb.objc_msgSend_ptr)(sm, hey_tb.sel_encodeSoftmax, cb, matIn, matOut);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_commit);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_waitUntilCompleted);

  if (!((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_error)) {
    if (!out_zc) {
      const char *src = (const char *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(bufOut, hey_tb.sel_contents);
      if (rb == tight_rb) {
        memcpy(out_ptr, src, bytes);
      } else {
        for (size_t r = 0; r < rows; r++) memcpy((char *)out_ptr + r * tight_rb, src + r * rb, tight_rb);
      }
    }
    ok = 1;
  }

  hey_objc_release(sm);
  hey_objc_release(matOut);
  hey_objc_release(matIn);

cleanup:
  if (!out_zc && bufOut) hey_objc_release(bufOut);
  if (!in_zc && bufIn) hey_objc_release(bufIn);
  if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
  return ok;
}
#endif /* __APPLE__ */

#if defined(__linux__)
static int hey_cuda_cublas_gemm_f32(size_t M, size_t N, size_t K, float alpha,
                                    const float *A, const float *B, float *C) {
  if (!hey_tb.cuda_available || !hey_tb.cublas_handle) return 0;
  void *dA = NULL, *dB = NULL, *dC = NULL;
  size_t sA = M * K * sizeof(float), sB = K * N * sizeof(float), sC = M * N * sizeof(float);
  double t0 = hey_tensor_now_us();
  if (hey_tb.cuda_malloc(&dA, sA) != 0) return 0;
  if (hey_tb.cuda_malloc(&dB, sB) != 0) { hey_tb.cuda_free(dA); return 0; }
  if (hey_tb.cuda_malloc(&dC, sC) != 0) { hey_tb.cuda_free(dB); hey_tb.cuda_free(dA); return 0; }
  double t1 = hey_tensor_now_us();
  hey_tensor_last_setup_us += (t1 - t0);
  int ok = 0;
  float beta = 0.0f;
  if (hey_tb.cuda_memcpy(dA, A, sA, 1) == 0 && hey_tb.cuda_memcpy(dB, B, sB, 1) == 0) {
    double t2 = hey_tensor_now_us();
    hey_tensor_last_convert_us += (t2 - t1);
    /* Row-major C = A*B equals col-major C^T = B^T * A^T. */
    pthread_mutex_lock(&hey_tb.cublas_mutex);
    int st = hey_tb.cublas_sgemm(hey_tb.cublas_handle, 0, 0, (int)N, (int)M, (int)K,
                                 &alpha, (const float *)dB, (int)N,
                                 (const float *)dA, (int)K,
                                 &beta, (float *)dC, (int)N);
    if (st == 0 && hey_tb.cuda_sync) (void)hey_tb.cuda_sync();
    pthread_mutex_unlock(&hey_tb.cublas_mutex);
    double t3 = hey_tensor_now_us();
    hey_tensor_last_sync_us += (t3 - t2);
    if (st == 0 && hey_tb.cuda_memcpy(C, dC, sC, 2) == 0) {
      hey_tensor_last_convert_us += (hey_tensor_now_us() - t3);
      ok = 1;
    }
  }
  hey_tb.cuda_free(dC);
  hey_tb.cuda_free(dB);
  hey_tb.cuda_free(dA);
  return ok;
}

static int hey_cuda_cublas_gemm_f64(size_t M, size_t N, size_t K, double alpha,
                                    const double *A, const double *B, double *C) {
  if (!hey_tb.cuda_available || !hey_tb.cublas_handle) return 0;
  void *dA = NULL, *dB = NULL, *dC = NULL;
  size_t sA = M * K * sizeof(double), sB = K * N * sizeof(double), sC = M * N * sizeof(double);
  double t0 = hey_tensor_now_us();
  if (hey_tb.cuda_malloc(&dA, sA) != 0) return 0;
  if (hey_tb.cuda_malloc(&dB, sB) != 0) { hey_tb.cuda_free(dA); return 0; }
  if (hey_tb.cuda_malloc(&dC, sC) != 0) { hey_tb.cuda_free(dB); hey_tb.cuda_free(dA); return 0; }
  double t1 = hey_tensor_now_us();
  hey_tensor_last_setup_us += (t1 - t0);
  int ok = 0;
  double beta = 0.0;
  if (hey_tb.cuda_memcpy(dA, A, sA, 1) == 0 && hey_tb.cuda_memcpy(dB, B, sB, 1) == 0) {
    double t2 = hey_tensor_now_us();
    hey_tensor_last_convert_us += (t2 - t1);
    pthread_mutex_lock(&hey_tb.cublas_mutex);
    int st = hey_tb.cublas_dgemm(hey_tb.cublas_handle, 0, 0, (int)N, (int)M, (int)K,
                                 &alpha, (const double *)dB, (int)N,
                                 (const double *)dA, (int)K,
                                 &beta, (double *)dC, (int)N);
    if (st == 0 && hey_tb.cuda_sync) (void)hey_tb.cuda_sync();
    pthread_mutex_unlock(&hey_tb.cublas_mutex);
    double t3 = hey_tensor_now_us();
    hey_tensor_last_sync_us += (t3 - t2);
    if (st == 0 && hey_tb.cuda_memcpy(C, dC, sC, 2) == 0) {
      hey_tensor_last_convert_us += (hey_tensor_now_us() - t3);
      ok = 1;
    }
  }
  hey_tb.cuda_free(dC);
  hey_tb.cuda_free(dB);
  hey_tb.cuda_free(dA);
  return ok;
}
#endif

