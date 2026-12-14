// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Hey Tensor & Hardware Acceleration PAL (Phase 1: v0.99.619a)
 *
 * Modular archive member (jyt_rt_member_tensor.o in libjyt_rt.a):
 *   - Programs that do NOT import stdlib:Tensor / Matrix / NeuralNetwork /
 *     Transformer never pull this object and link 0 GPU/BLAS libraries.
 *   - Pure C11 (-Wall -Wextra -Werror clean on Clang and GCC 13+).
 *   - Lazy dlopen for Apple Accelerate (AMX), Apple Metal 4 + MPS Unified
 *     Memory (MTLResourceStorageModeShared via pure-C objc_msgSend), Linux
 *     OpenBLAS, NVIDIA CUDA/cuBLAS, and Vulkan device discovery.
 *   - Immutable value semantics with atomic RC (L-ACT-36 cross-actor zero-copy
 *     safe), L-LAN-18 finiteness enforcement, and cooperative L-ACT-37 yields.
 * ============================================================================ */

#if JYT_RT_IN_TENSOR

#define JYT_TENSOR_MAX_DIMS 32

typedef enum {
  JYT_TENSOR_F32   = 0,
  JYT_TENSOR_F64   = 1,
  JYT_TENSOR_I64   = 2,
  JYT_TENSOR_F16   = 3,
  JYT_TENSOR_BF16  = 4,
  JYT_TENSOR_QINT8 = 5,
  JYT_TENSOR_QINT4 = 6
} JytTensorDType;

typedef enum {
  JYT_TENSOR_DEV_AUTO   = 0,
  JYT_TENSOR_DEV_CPU    = 1,
  JYT_TENSOR_DEV_GPU    = 2,
  JYT_TENSOR_DEV_SCALAR = 3
} JytTensorDevice;

typedef struct JytTensorStorage {
  atomic_size_t refs;
  uint8_t dtype;
  uint8_t is_metal_shared;
  size_t count;
  size_t byte_len;
  void *data;
  void *mtl_buffer;
  uint32_t q_group_size;
  size_t q_scales_count;
  size_t q_scales_byte_len;
  uint16_t *q_scales;
  void *q_scales_mtl_buffer;
  uint8_t q_scales_metal_shared;
} JytTensorStorage;

struct JytTensor {
  atomic_size_t refs;
  JytTensorStorage *storage;
  uint8_t dtype;
  uint8_t device_pref;
  uint8_t ndim;
  uint8_t is_contiguous;
  size_t offset;
  size_t numel;
  int64_t shape[JYT_TENSOR_MAX_DIMS];
  int64_t strides[JYT_TENSOR_MAX_DIMS];
};

static _Thread_local const char *jyt_tensor_last_backend = "none";
static _Thread_local const char *jyt_tensor_last_fallback_reason = "";
static _Thread_local const char *jyt_tensor_last_policy_reason = "";
static _Thread_local const char *jyt_tensor_last_dtype = "none";
static _Thread_local const char *jyt_tensor_last_device_req = "none";
static _Thread_local double jyt_tensor_last_setup_us = 0.0;
static _Thread_local double jyt_tensor_last_convert_us = 0.0;
static _Thread_local double jyt_tensor_last_sync_us = 0.0;

static inline double jyt_tensor_now_us(void) {
  return (double)jyt_now_ns() * 0.001;
}

/* ----------------------------------------------------------------------------
 * Lazy dlopen hardware backend table (initialized once, 0 link-time deps)
 * ---------------------------------------------------------------------------- */

enum {
  JYT_CBLAS_ROW_MAJOR = 101,
  JYT_CBLAS_NO_TRANS  = 111,
  JYT_CBLAS_TRANS     = 112
};

typedef void (*JytCblasSgemmFn)(int order, int transA, int transB,
                                int M, int N, int K,
                                float alpha, const float *A, int lda,
                                const float *B, int ldb,
                                float beta, float *C, int ldc);
typedef void (*JytCblasDgemmFn)(int order, int transA, int transB,
                                int M, int N, int K,
                                double alpha, const double *A, int lda,
                                const double *B, int ldb,
                                double beta, double *C, int ldc);

#if defined(__APPLE__)
#if defined(__aarch64__)
typedef bool JytObjcBool;
#else
typedef signed char JytObjcBool;
#endif
typedef void (*JytVdspVaddFFn)(const float *, long, const float *, long, float *, long, unsigned long);
typedef void (*JytVdspVaddDFn)(const double *, long, const double *, long, double *, long, unsigned long);
typedef void (*JytVdspVsubFFn)(const float *, long, const float *, long, float *, long, unsigned long);
typedef void (*JytVdspVsubDFn)(const double *, long, const double *, long, double *, long, unsigned long);
typedef void (*JytVdspVmulFFn)(const float *, long, const float *, long, float *, long, unsigned long);
typedef void (*JytVdspVmulDFn)(const double *, long, const double *, long, double *, long, unsigned long);
typedef void (*JytVdspVsmulFFn)(const float *, long, const float *, float *, long, unsigned long);
typedef void (*JytVdspVsmulDFn)(const double *, long, const double *, double *, long, unsigned long);
typedef void (*JytVdspSveFFn)(const float *, long, float *, unsigned long);
typedef void (*JytVdspSveDFn)(const double *, long, double *, unsigned long);
typedef void (*JytVdspMtransFFn)(const float *, long, float *, long, unsigned long, unsigned long);
typedef void (*JytVdspMtransDFn)(const double *, long, double *, long, unsigned long, unsigned long);
typedef void (*JytVvexpfFn)(float *, const float *, const int *);
typedef void (*JytVvexpFn)(double *, const double *, const int *);

typedef void *(*JytObjcGetClassFn)(const char *);
typedef void *(*JytSelRegisterFn)(const char *);
typedef void *(*JytAutoreleasePushFn)(void);
typedef void (*JytAutoreleasePopFn)(void *);
typedef void *(*JytMtlCreateDefaultDeviceFn)(void);

#define JYT_MPS_DATA_TYPE_FLOAT32  0x10000020u
#define JYT_MPS_DATA_TYPE_FLOAT16  0x10000010u
#define JYT_MPS_DATA_TYPE_BFLOAT16 0x90000010u

#ifndef JYT_MTL_SIZE_DEFINED
#define JYT_MTL_SIZE_DEFINED
typedef struct JytMtlSize {
  size_t width;
  size_t height;
  size_t depth;
} JytMtlSize;
#endif
#endif /* __APPLE__ */

#if defined(__linux__)
typedef int (*JytCudaGetDeviceCountFn)(int *);
typedef int (*JytCudaMallocFn)(void **, size_t);
typedef int (*JytCudaFreeFn)(void *);
typedef int (*JytCudaMemcpyFn)(void *, const void *, size_t, int);
typedef int (*JytCudaDeviceSyncFn)(void);
typedef int (*JytCublasCreateFn)(void **);
typedef int (*JytCublasSgemmFn)(void *, int, int, int, int, int,
                                const float *, const float *, int,
                                const float *, int,
                                const float *, float *, int);
typedef int (*JytCublasDgemmFn)(void *, int, int, int, int, int,
                                const double *, const double *, int,
                                const double *, int,
                                const double *, double *, int);
#endif

typedef struct JytTensorBackends {
  int accelerate_available;
  int openblas_available;
  int metal_available;
  int mpsgraph_available;
  int metal_compute_available;
  int cuda_available;
  int vulkan_available;
  int unified_memory;
  uint64_t gpu_memory_bytes;
  char gpu_name[128];

  JytCblasSgemmFn cblas_sgemm;
  JytCblasDgemmFn cblas_dgemm;

#if defined(__APPLE__)
  JytVdspVaddFFn vdsp_vadd_f;
  JytVdspVaddDFn vdsp_vadd_d;
  JytVdspVsubFFn vdsp_vsub_f;
  JytVdspVsubDFn vdsp_vsub_d;
  JytVdspVmulFFn vdsp_vmul_f;
  JytVdspVmulDFn vdsp_vmul_d;
  JytVdspVsmulFFn vdsp_vsmul_f;
  JytVdspVsmulDFn vdsp_vsmul_d;
  JytVdspSveFFn vdsp_sve_f;
  JytVdspSveDFn vdsp_sve_d;
  JytVdspMtransFFn vdsp_mtrans_f;
  JytVdspMtransDFn vdsp_mtrans_d;
  JytVvexpfFn vvexpf_fn;
  JytVvexpFn vvexp_fn;

  void *objc_msgSend_ptr;
  JytObjcGetClassFn objc_getClass;
  JytSelRegisterFn sel_registerName;
  JytAutoreleasePushFn pool_push;
  JytAutoreleasePopFn pool_pop;

  void *mtl_device;
  void *mtl_queue;
  void *cls_nsstring;
  void *cls_mps_desc;
  void *cls_mps_matrix;
  void *cls_mps_matmul;
  void *cls_mps_softmax;
  void *cls_mps_graph;

  void *sel_alloc;
  void *sel_release;
  void *sel_name;
  void *sel_utf8String;
  void *sel_stringWithUTF8String;
  void *sel_hasUnifiedMemory;
  void *sel_recommendedMaxWorkingSetSize;
  void *sel_maxBufferLength;
  uint64_t mtl_max_buffer_length;
  void *sel_newCommandQueue;
  void *sel_newBufferWithLengthOptions;
  void *sel_contents;
  void *sel_commandBuffer;
  void *sel_commit;
  void *sel_waitUntilCompleted;
  void *sel_error;
  void *sel_rowBytesForColumnsDataType;
  void *sel_matrixDescriptor2D;
  void *sel_matrixDescriptor3D;
  void *sel_initWithBufferDescriptor;
  void *sel_initMatmul;
  void *sel_setBatchSize;
  void *sel_encodeMatmul;
  void *sel_initWithDevice;
  void *sel_encodeSoftmax;

  /* Metal 4 compute pipeline selectors & cached PSOs */
  void *sel_newLibraryWithSource;
  void *sel_newFunctionWithName;
  void *sel_newComputePipelineState;
  void *sel_computeCommandEncoder;
  void *sel_setComputePipelineState;
  void *sel_setBufferOffsetAtIndex;
  void *sel_setBytesLengthAtIndex;
  void *sel_dispatchThreads;
  void *sel_dispatchThreadgroups;
  void *sel_endEncoding;

  void *pso_binop_f32;
  void *pso_binop_f16;
  void *pso_scale_f32;
  void *pso_scale_f16;
  void *pso_relu_f32;
  void *pso_relu_f16;
  void *pso_gelu_f32;
  void *pso_gelu_f16;
  void *pso_silu_f32;
  void *pso_silu_f16;
  void *pso_swiglu_f32;
  void *pso_swiglu_f16;
  void *pso_rms_norm_f32;
  void *pso_rms_norm_f16;
  void *pso_layer_norm_f32;
  void *pso_layer_norm_f16;
  void *pso_layer_norm_res_f32;
  void *pso_layer_norm_res_f16;
  void *pso_softmax_f32;
  void *pso_softmax_f16;
  void *pso_adamw_f32;
  void *pso_flash_attn_f32;
  void *pso_flash_attn_f16;
  void *pso_matmul_qint8_f32;
  void *pso_matmul_qint4_f32;
  void *pso_dequant_qint8_f32;
  void *pso_dequant_qint4_f32;
  void *pso_bf16_to_f32;
  void *pso_f32_to_bf16;
  void *pso_gemm_f32;
  void *pso_gemm_f16;
  void *pso_check_finite_f32;
  void *pso_check_finite_f16;
  void *mtl_finite_flags_buf;
  void *mtl_finite_flags_ptr;
  atomic_uint mtl_finite_slots_busy[64];
  int metal_finite_available;
  void *pso_argmax_rows_f32;
  void *pso_argmax_rows_f16;
  void *pso_top_k_rows_f32;
  void *pso_top_k_rows_f16;
  int metal_reduce_available;
#endif

#if defined(__linux__)
  JytCudaGetDeviceCountFn cuda_get_device_count;
  JytCudaMallocFn cuda_malloc;
  JytCudaFreeFn cuda_free;
  JytCudaMemcpyFn cuda_memcpy;
  JytCudaDeviceSyncFn cuda_sync;
  JytCublasCreateFn cublas_create;
  JytCublasSgemmFn cublas_sgemm;
  JytCublasDgemmFn cublas_dgemm;
  void *cublas_handle;
  pthread_mutex_t cublas_mutex;
#endif
} JytTensorBackends;

typedef struct JytTensorHwProfile {
  int has_gpu;
  int is_metal;
  int is_cuda;
  int has_accelerate;
  int has_openblas;
  double cpu_dispatch_us;
  double cpu_flops_per_us_f32;
  double cpu_flops_per_us_f64;
  double cpu_bytes_per_us;
  double cpu_elem_bytes_per_us;
  double cpu_f16_conv_bytes_per_us;
  double gpu_dispatch_us;
  double gpu_graph_dispatch_us;
  double gpu_graph_op_us;
  double gpu_flops_per_us_f32;
  double gpu_flops_per_us_f16;
  double gpu_flops_per_us_bf16;
  double gpu_flops_per_us_f64;
  double gpu_bytes_per_us;
  double gpu_stage_bytes_per_us;
  double max_gpu_buf_bytes;
  double gpu_mem_limit_bytes;
  int env_override_valid;
  int env_override_active;
  uint8_t env_override_dev;
  char env_override_err[192];
} JytTensorHwProfile;

static JytTensorBackends jyt_tb;
static JytTensorHwProfile jyt_hw_prof;
static pthread_once_t jyt_tb_cpu_once = PTHREAD_ONCE_INIT;
static pthread_once_t jyt_tb_gpu_once = PTHREAD_ONCE_INIT;

static void jyt_tensor_hw_profile_init_cpu(JytTensorHwProfile *prof);
static void jyt_tensor_hw_profile_init_gpu(JytTensorHwProfile *prof);

#if defined(__APPLE__)
static void jyt_objc_release(void *obj) {
  if (!obj || !jyt_tb.objc_msgSend_ptr || !jyt_tb.sel_release) return;
  typedef void (*ReleaseFn)(void *, void *);
  ((ReleaseFn)jyt_tb.objc_msgSend_ptr)(obj, jyt_tb.sel_release);
}

static void *jyt_metal_new_shared_buffer(size_t length) {
  if (!jyt_tb.metal_available || !jyt_tb.mtl_device || !jyt_tb.sel_newBufferWithLengthOptions) return NULL;
  if (jyt_tb.mtl_max_buffer_length > 0u && (uint64_t)length > jyt_tb.mtl_max_buffer_length) return NULL;
  typedef void *(*NewBufFn)(void *, void *, size_t, size_t);
  return ((NewBufFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_device, jyt_tb.sel_newBufferWithLengthOptions, length, 0u);
}
#endif

static void jyt_tensor_cpu_backends_init_impl(void) {
  if (!jyt_tb.gpu_name[0]) snprintf(jyt_tb.gpu_name, sizeof(jyt_tb.gpu_name), "%s", "none");

#if defined(__APPLE__) && !defined(_WIN32)
  /* 1. Lazy dlopen Apple Accelerate (AMX cblas_sgemm / cblas_dgemm / vDSP / vForce). */
  void *acc = dlopen("/System/Library/Frameworks/Accelerate.framework/Accelerate", RTLD_LAZY | RTLD_LOCAL);
  if (acc) {
    jyt_tb.cblas_sgemm = (JytCblasSgemmFn)dlsym(acc, "cblas_sgemm");
    jyt_tb.cblas_dgemm = (JytCblasDgemmFn)dlsym(acc, "cblas_dgemm");
    jyt_tb.vdsp_vadd_f = (JytVdspVaddFFn)dlsym(acc, "vDSP_vadd");
    jyt_tb.vdsp_vadd_d = (JytVdspVaddDFn)dlsym(acc, "vDSP_vaddD");
    jyt_tb.vdsp_vsub_f = (JytVdspVsubFFn)dlsym(acc, "vDSP_vsub");
    jyt_tb.vdsp_vsub_d = (JytVdspVsubDFn)dlsym(acc, "vDSP_vsubD");
    jyt_tb.vdsp_vmul_f = (JytVdspVmulFFn)dlsym(acc, "vDSP_vmul");
    jyt_tb.vdsp_vmul_d = (JytVdspVmulDFn)dlsym(acc, "vDSP_vmulD");
    jyt_tb.vdsp_vsmul_f = (JytVdspVsmulFFn)dlsym(acc, "vDSP_vsmul");
    jyt_tb.vdsp_vsmul_d = (JytVdspVsmulDFn)dlsym(acc, "vDSP_vsmulD");
    jyt_tb.vdsp_sve_f = (JytVdspSveFFn)dlsym(acc, "vDSP_sve");
    jyt_tb.vdsp_sve_d = (JytVdspSveDFn)dlsym(acc, "vDSP_sveD");
    jyt_tb.vdsp_mtrans_f = (JytVdspMtransFFn)dlsym(acc, "vDSP_mtrans");
    jyt_tb.vdsp_mtrans_d = (JytVdspMtransDFn)dlsym(acc, "vDSP_mtransD");
    jyt_tb.vvexpf_fn = (JytVvexpfFn)dlsym(acc, "vvexpf");
    jyt_tb.vvexp_fn = (JytVvexpFn)dlsym(acc, "vvexp");
    if (jyt_tb.cblas_sgemm && jyt_tb.cblas_dgemm) {
      jyt_tb.accelerate_available = 1;
    }
  }
#elif defined(__linux__) && !defined(_WIN32)
  /* 1. Lazy dlopen OpenBLAS for CPU GEMM. */
  const char *blas_names[] = {"libopenblas.so.0", "libopenblas.so", "libblas.so.3", NULL};
  for (int i = 0; blas_names[i]; i++) {
    void *h = dlopen(blas_names[i], RTLD_LAZY | RTLD_LOCAL);
    if (h) {
      JytCblasSgemmFn sf = (JytCblasSgemmFn)dlsym(h, "cblas_sgemm");
      JytCblasDgemmFn df = (JytCblasDgemmFn)dlsym(h, "cblas_dgemm");
      if (sf && df) {
        jyt_tb.cblas_sgemm = sf;
        jyt_tb.cblas_dgemm = df;
        jyt_tb.openblas_available = 1;
        break;
      }
    }
  }
#endif
  jyt_tensor_hw_profile_init_cpu(&jyt_hw_prof);
}

static inline void jyt_tensor_cpu_backends_ensure(void) {
  pthread_once(&jyt_tb_cpu_once, jyt_tensor_cpu_backends_init_impl);
}

static void jyt_tensor_gpu_backends_init_impl(void) {
  jyt_tensor_cpu_backends_ensure();

#if defined(__APPLE__) && !defined(_WIN32)
  /* 2. Lazy dlopen Metal + MetalPerformanceShaders via pure-C libobjc. */
  void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY | RTLD_LOCAL);
  void *mtl = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_LAZY | RTLD_LOCAL);
  void *mps = dlopen("/System/Library/Frameworks/MetalPerformanceShaders.framework/MetalPerformanceShaders", RTLD_LAZY | RTLD_LOCAL);
  if (objc && mtl && mps) {
    jyt_tb.objc_msgSend_ptr = dlsym(objc, "objc_msgSend");
    jyt_tb.objc_getClass = (JytObjcGetClassFn)dlsym(objc, "objc_getClass");
    jyt_tb.sel_registerName = (JytSelRegisterFn)dlsym(objc, "sel_registerName");
    jyt_tb.pool_push = (JytAutoreleasePushFn)dlsym(objc, "objc_autoreleasePoolPush");
    jyt_tb.pool_pop = (JytAutoreleasePopFn)dlsym(objc, "objc_autoreleasePoolPop");
    JytMtlCreateDefaultDeviceFn create_dev = (JytMtlCreateDefaultDeviceFn)dlsym(mtl, "MTLCreateSystemDefaultDevice");

    if (jyt_tb.objc_msgSend_ptr && jyt_tb.objc_getClass && jyt_tb.sel_registerName && create_dev) {
      void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
      jyt_tb.sel_alloc = jyt_tb.sel_registerName("alloc");
      jyt_tb.sel_release = jyt_tb.sel_registerName("release");
      jyt_tb.sel_name = jyt_tb.sel_registerName("name");
      jyt_tb.sel_utf8String = jyt_tb.sel_registerName("UTF8String");
      jyt_tb.sel_stringWithUTF8String = jyt_tb.sel_registerName("stringWithUTF8String:");
      jyt_tb.sel_hasUnifiedMemory = jyt_tb.sel_registerName("hasUnifiedMemory");
      jyt_tb.sel_recommendedMaxWorkingSetSize = jyt_tb.sel_registerName("recommendedMaxWorkingSetSize");
      jyt_tb.sel_maxBufferLength = jyt_tb.sel_registerName("maxBufferLength");
      jyt_tb.sel_newCommandQueue = jyt_tb.sel_registerName("newCommandQueue");
      jyt_tb.sel_newBufferWithLengthOptions = jyt_tb.sel_registerName("newBufferWithLength:options:");
      jyt_tb.sel_contents = jyt_tb.sel_registerName("contents");
      jyt_tb.sel_commandBuffer = jyt_tb.sel_registerName("commandBuffer");
      jyt_tb.sel_commit = jyt_tb.sel_registerName("commit");
      jyt_tb.sel_waitUntilCompleted = jyt_tb.sel_registerName("waitUntilCompleted");
      jyt_tb.sel_error = jyt_tb.sel_registerName("error");
      jyt_tb.sel_rowBytesForColumnsDataType = jyt_tb.sel_registerName("rowBytesForColumns:dataType:");
      jyt_tb.sel_matrixDescriptor2D = jyt_tb.sel_registerName("matrixDescriptorWithRows:columns:rowBytes:dataType:");
      jyt_tb.sel_matrixDescriptor3D = jyt_tb.sel_registerName("matrixDescriptorWithRows:columns:matrices:rowBytes:matrixBytes:dataType:");
      jyt_tb.sel_initWithBufferDescriptor = jyt_tb.sel_registerName("initWithBuffer:descriptor:");
      jyt_tb.sel_initMatmul = jyt_tb.sel_registerName("initWithDevice:transposeLeft:transposeRight:resultRows:resultColumns:interiorColumns:alpha:beta:");
      jyt_tb.sel_setBatchSize = jyt_tb.sel_registerName("setBatchSize:");
      jyt_tb.sel_encodeMatmul = jyt_tb.sel_registerName("encodeToCommandBuffer:leftMatrix:rightMatrix:resultMatrix:");
      jyt_tb.sel_initWithDevice = jyt_tb.sel_registerName("initWithDevice:");
      jyt_tb.sel_encodeSoftmax = jyt_tb.sel_registerName("encodeToCommandBuffer:inputMatrix:resultMatrix:");

      jyt_tb.sel_newLibraryWithSource = jyt_tb.sel_registerName("newLibraryWithSource:options:error:");
      jyt_tb.sel_newFunctionWithName = jyt_tb.sel_registerName("newFunctionWithName:");
      jyt_tb.sel_newComputePipelineState = jyt_tb.sel_registerName("newComputePipelineStateWithFunction:error:");
      jyt_tb.sel_computeCommandEncoder = jyt_tb.sel_registerName("computeCommandEncoder");
      jyt_tb.sel_setComputePipelineState = jyt_tb.sel_registerName("setComputePipelineState:");
      jyt_tb.sel_setBufferOffsetAtIndex = jyt_tb.sel_registerName("setBuffer:offset:atIndex:");
      jyt_tb.sel_setBytesLengthAtIndex = jyt_tb.sel_registerName("setBytes:length:atIndex:");
      jyt_tb.sel_dispatchThreads = jyt_tb.sel_registerName("dispatchThreads:threadsPerThreadgroup:");
      jyt_tb.sel_dispatchThreadgroups = jyt_tb.sel_registerName("dispatchThreadgroups:threadsPerThreadgroup:");
      jyt_tb.sel_endEncoding = jyt_tb.sel_registerName("endEncoding");

      jyt_tb.cls_nsstring = jyt_tb.objc_getClass("NSString");
      jyt_tb.cls_mps_desc = jyt_tb.objc_getClass("MPSMatrixDescriptor");
      jyt_tb.cls_mps_matrix = jyt_tb.objc_getClass("MPSMatrix");
      jyt_tb.cls_mps_matmul = jyt_tb.objc_getClass("MPSMatrixMultiplication");
      jyt_tb.cls_mps_softmax = jyt_tb.objc_getClass("MPSMatrixSoftMax");

      /* 3. Lazy dlopen MetalPerformanceShadersGraph (MPSGraph availability probe). */
      void *mpsg = dlopen("/System/Library/Frameworks/MetalPerformanceShadersGraph.framework/MetalPerformanceShadersGraph", RTLD_LAZY | RTLD_LOCAL);
      if (mpsg) {
        jyt_tb.cls_mps_graph = jyt_tb.objc_getClass("MPSGraph");
        if (jyt_tb.cls_mps_graph) jyt_tb.mpsgraph_available = 1;
      }

      void *dev = create_dev();
      if (dev && jyt_tb.cls_mps_desc && jyt_tb.cls_mps_matrix && jyt_tb.cls_mps_matmul) {
        typedef void *(*ObjNoArgFn)(void *, void *);
        typedef const char *(*CstrNoArgFn)(void *, void *);
        typedef JytObjcBool (*BoolNoArgFn)(void *, void *);
        typedef uint64_t (*U64NoArgFn)(void *, void *);

        void *queue = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(dev, jyt_tb.sel_newCommandQueue);
        if (queue) {
          jyt_tb.mtl_device = dev;
          jyt_tb.mtl_queue = queue;
          jyt_tb.metal_available = 1;
          void *ns_name = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(dev, jyt_tb.sel_name);
          if (ns_name) {
            const char *cname = ((CstrNoArgFn)jyt_tb.objc_msgSend_ptr)(ns_name, jyt_tb.sel_utf8String);
            if (cname && cname[0]) snprintf(jyt_tb.gpu_name, sizeof(jyt_tb.gpu_name), "%s", cname);
          }
          jyt_tb.unified_memory = ((BoolNoArgFn)jyt_tb.objc_msgSend_ptr)(dev, jyt_tb.sel_hasUnifiedMemory) ? 1 : 0;
          jyt_tb.gpu_memory_bytes = ((U64NoArgFn)jyt_tb.objc_msgSend_ptr)(dev, jyt_tb.sel_recommendedMaxWorkingSetSize);
          jyt_tb.mtl_max_buffer_length = jyt_tb.sel_maxBufferLength
            ? ((U64NoArgFn)jyt_tb.objc_msgSend_ptr)(dev, jyt_tb.sel_maxBufferLength)
            : 0u;
        } else {
          jyt_objc_release(dev);
        }
      }
      if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    }
  }
#elif defined(__linux__) && !defined(_WIN32)
  /* 2. Lazy dlopen NVIDIA CUDA + cuBLAS (0 DT_NEEDED). */
  pthread_mutex_init(&jyt_tb.cublas_mutex, NULL);
  const char *cudart_names[] = {"libcudart.so", "libcudart.so.12", "libcudart.so.11", NULL};
  const char *cublas_names[] = {"libcublas.so", "libcublas.so.12", "libcublas.so.11", NULL};
  void *hcrt = NULL, *hcbl = NULL;
  for (int i = 0; cudart_names[i] && !hcrt; i++) hcrt = dlopen(cudart_names[i], RTLD_LAZY | RTLD_LOCAL);
  for (int i = 0; cublas_names[i] && !hcbl; i++) hcbl = dlopen(cublas_names[i], RTLD_LAZY | RTLD_LOCAL);
  if (hcrt && hcbl) {
    jyt_tb.cuda_get_device_count = (JytCudaGetDeviceCountFn)dlsym(hcrt, "cudaGetDeviceCount");
    jyt_tb.cuda_malloc = (JytCudaMallocFn)dlsym(hcrt, "cudaMalloc");
    jyt_tb.cuda_free = (JytCudaFreeFn)dlsym(hcrt, "cudaFree");
    jyt_tb.cuda_memcpy = (JytCudaMemcpyFn)dlsym(hcrt, "cudaMemcpy");
    jyt_tb.cuda_sync = (JytCudaDeviceSyncFn)dlsym(hcrt, "cudaDeviceSynchronize");
    jyt_tb.cublas_create = (JytCublasCreateFn)dlsym(hcbl, "cublasCreate_v2");
    jyt_tb.cublas_sgemm = (JytCublasSgemmFn)dlsym(hcbl, "cublasSgemm_v2");
    jyt_tb.cublas_dgemm = (JytCublasDgemmFn)dlsym(hcbl, "cublasDgemm_v2");
    int dev_count = 0;
    if (jyt_tb.cuda_get_device_count && jyt_tb.cuda_malloc && jyt_tb.cuda_free &&
        jyt_tb.cuda_memcpy && jyt_tb.cublas_create && jyt_tb.cublas_sgemm && jyt_tb.cublas_dgemm &&
        jyt_tb.cuda_get_device_count(&dev_count) == 0 && dev_count > 0 &&
        jyt_tb.cublas_create(&jyt_tb.cublas_handle) == 0) {
      jyt_tb.cuda_available = 1;
      snprintf(jyt_tb.gpu_name, sizeof(jyt_tb.gpu_name), "CUDA GPU (%d device%s)", dev_count, dev_count == 1 ? "" : "s");
    }
  }

  /* 3. Lazy dlopen Vulkan probe (device availability discovery). */
  const char *vk_names[] = {"libvulkan.so.1", "libvulkan.so", NULL};
  for (int i = 0; vk_names[i]; i++) {
    void *hvk = dlopen(vk_names[i], RTLD_LAZY | RTLD_LOCAL);
    if (hvk && dlsym(hvk, "vkCreateInstance") && dlsym(hvk, "vkEnumeratePhysicalDevices")) {
      jyt_tb.vulkan_available = 1;
      if (!jyt_tb.cuda_available) {
        snprintf(jyt_tb.gpu_name, sizeof(jyt_tb.gpu_name), "%s", "Vulkan GPU");
      }
      break;
    }
  }
#endif
  jyt_tensor_hw_profile_init_gpu(&jyt_hw_prof);
}

static inline void jyt_tensor_backends_ensure(void) {
  pthread_once(&jyt_tb_gpu_once, jyt_tensor_gpu_backends_init_impl);
}

static inline void jyt_tensor_backends_ensure_for_dev(uint8_t dev) {
  if (dev == JYT_TENSOR_DEV_CPU || dev == JYT_TENSOR_DEV_SCALAR) {
    jyt_tensor_cpu_backends_ensure();
  } else {
    jyt_tensor_backends_ensure();
  }
}

static inline int jyt_tensor_gpu_available(void) {
  jyt_tensor_backends_ensure();
  return jyt_tb.metal_available || jyt_tb.cuda_available;
}

static inline void jyt_tensor_cooperative_yield(size_t work_ops) {
  if (work_ops >= 4000000u && jyt_rt_actor_ops && jyt_rt_actor_ops->fiber_preempt_yield) {
    jyt_rt_actor_ops->fiber_preempt_yield();
  }
}

/* ----------------------------------------------------------------------------
 * IEEE-754 FP16 (binary16) & BF16 (bfloat16) Exact Bit-Level Conversions (C11)
 * ---------------------------------------------------------------------------- */

static inline uint16_t jyt_f32_to_f16(float f) {
  uint32_t u = 0;
  memcpy(&u, &f, sizeof(u));
  uint32_t sign = (u >> 16u) & 0x8000u;
  uint32_t exp = (u >> 23u) & 0xFFu;
  uint32_t mant = u & 0x007FFFFFu;
  if (exp == 0xFFu) {
    if (mant != 0u) return (uint16_t)(sign | 0x7E00u | (mant >> 13u));
    return (uint16_t)(sign | 0x7C00u);
  }
  int new_exp = (int)exp - 127 + 15;
  if (new_exp >= 31) return (uint16_t)(sign | 0x7C00u);
  if (new_exp <= 0) {
    if (new_exp < -10) return (uint16_t)sign;
    mant |= 0x00800000u;
    uint32_t shift = (uint32_t)(14 - new_exp);
    uint32_t half_bit = 1u << (shift - 1u);
    uint32_t mask = (1u << shift) - 1u;
    uint32_t rem = mant & mask;
    uint32_t res = mant >> shift;
    if (rem > half_bit || (rem == half_bit && (res & 1u))) res++;
    return (uint16_t)(sign | res);
  }
  uint32_t rem = mant & 0x1FFFu;
  uint32_t res = mant >> 13u;
  if (rem > 0x1000u || (rem == 0x1000u && (res & 1u))) {
    res++;
    if (res == 0x400u) { res = 0u; new_exp++; }
  }
  if (new_exp >= 31) return (uint16_t)(sign | 0x7C00u);
  return (uint16_t)(sign | ((uint32_t)new_exp << 10u) | res);
}

static inline float jyt_f16_to_f32(uint16_t h) {
  uint32_t sign = ((uint32_t)(h & 0x8000u)) << 16u;
  uint32_t exp = (h >> 10u) & 0x1Fu;
  uint32_t mant = h & 0x03FFu;
  uint32_t u = 0;
  if (exp == 0u) {
    if (mant == 0u) {
      u = sign;
    } else {
      int e = -14;
      while ((mant & 0x0400u) == 0u) { mant <<= 1u; e--; }
      mant &= 0x03FFu;
      u = sign | ((uint32_t)(e + 127) << 23u) | (mant << 13u);
    }
  } else if (exp == 31u) {
    u = sign | 0x7F800000u | (mant << 13u);
  } else {
    u = sign | ((exp + 112u) << 23u) | (mant << 13u);
  }
  float out = 0.0f;
  memcpy(&out, &u, sizeof(out));
  return out;
}

static inline uint16_t jyt_f32_to_bf16(float f) {
  uint32_t u = 0;
  memcpy(&u, &f, sizeof(u));
  if ((u & 0x7FFFFFFFu) > 0x7F800000u) return (uint16_t)((u >> 16u) | 0x0040u);
  uint32_t rounding = 0x7FFFu + ((u >> 16u) & 1u);
  return (uint16_t)((u + rounding) >> 16u);
}

static inline float jyt_bf16_to_f32(uint16_t b) {
  uint32_t u = ((uint32_t)b) << 16u;
  float out = 0.0f;
  memcpy(&out, &u, sizeof(out));
  return out;
}

static inline int jyt_f16_is_finite(uint16_t h) {
  return (h & 0x7C00u) != 0x7C00u;
}

static inline int jyt_bf16_is_finite(uint16_t b) {
  return (b & 0x7F80u) != 0x7F80u;
}

static inline int jyt_tensor_is_float_dtype(uint8_t dtype) {
  return dtype == JYT_TENSOR_F32 || dtype == JYT_TENSOR_F64 ||
         dtype == JYT_TENSOR_F16 || dtype == JYT_TENSOR_BF16;
}

static inline int jyt_tensor_is_quant_dtype(uint8_t dtype) {
  return dtype == JYT_TENSOR_QINT8 || dtype == JYT_TENSOR_QINT4;
}

/* ----------------------------------------------------------------------------
 * Storage & Tensor lifecycle (atomic RC, 64B aligned / Metal Unified Memory)
 * ---------------------------------------------------------------------------- */

static inline size_t jyt_tensor_dtype_size(uint8_t dtype) {
  if (dtype == JYT_TENSOR_F32) return sizeof(float);
  if (dtype == JYT_TENSOR_F64) return sizeof(double);
  if (dtype == JYT_TENSOR_F16 || dtype == JYT_TENSOR_BF16) return sizeof(uint16_t);
  if (dtype == JYT_TENSOR_QINT8 || dtype == JYT_TENSOR_QINT4) return sizeof(uint8_t);
  return sizeof(int64_t);
}

static inline int jyt_tensor_storage_byte_len_checked(size_t count, uint8_t dtype, size_t *byte_len_out) {
  if (dtype == JYT_TENSOR_QINT4) {
    if (count > SIZE_MAX - 1u) return 0;
    size_t bl = (count + 1u) / 2u;
    if (bl > SIZE_MAX - 64u) return 0;
    *byte_len_out = bl;
    return 1;
  }
  size_t esize = jyt_tensor_dtype_size(dtype);
  if (esize > 0u && count > (SIZE_MAX - 64u) / esize) return 0;
  *byte_len_out = count * esize;
  return 1;
}

static const char *jyt_tensor_dtype_name(uint8_t dtype) {
  if (dtype == JYT_TENSOR_F32) return "f32";
  if (dtype == JYT_TENSOR_F64) return "f64";
  if (dtype == JYT_TENSOR_F16) return "f16";
  if (dtype == JYT_TENSOR_BF16) return "bf16";
  if (dtype == JYT_TENSOR_QINT8) return "qint8";
  if (dtype == JYT_TENSOR_QINT4) return "qint4";
  return "i64";
}

static const char *jyt_tensor_device_name(uint8_t dev) {
  if (dev == JYT_TENSOR_DEV_CPU) return "cpu";
  if (dev == JYT_TENSOR_DEV_GPU) return "gpu";
  if (dev == JYT_TENSOR_DEV_SCALAR) return "scalar";
  return "auto";
}

static int jyt_tensor_parse_dtype(const JytValue *v, uint8_t *out) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == JYT_NIL) {
    *out = JYT_TENSOR_F64;
    return 1;
  }
  if (v->kind != JYT_STRING) {
    jyt_runtime_error("tensor: dtype must be a String ('f16', 'bf16', 'f32', 'f64', or 'i64')");
    return 0;
  }
  const char *s = jyt_string_value_data(v);
  size_t n = jyt_string_value_length(v);
  if (n == 3 && memcmp(s, "f32", 3) == 0) { *out = JYT_TENSOR_F32; return 1; }
  if (n == 3 && memcmp(s, "f64", 3) == 0) { *out = JYT_TENSOR_F64; return 1; }
  if (n == 3 && memcmp(s, "i64", 3) == 0) { *out = JYT_TENSOR_I64; return 1; }
  if (n == 3 && memcmp(s, "f16", 3) == 0) { *out = JYT_TENSOR_F16; return 1; }
  if (n == 4 && memcmp(s, "bf16", 4) == 0) { *out = JYT_TENSOR_BF16; return 1; }
  jyt_runtime_error("tensor: unsupported dtype (expected 'f16', 'bf16', 'f32', 'f64', or 'i64')");
  return 0;
}

static int jyt_tensor_parse_device(const JytValue *v, uint8_t *out) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == JYT_NIL) {
    *out = JYT_TENSOR_DEV_AUTO;
    return 1;
  }
  if (v->kind != JYT_STRING) {
    jyt_runtime_error("tensor: device must be a String ('auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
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
    /* Guardrail #1 (gpu_silent_cpu_fallback): explicit GPU request MUST fail loudly if absent. */
    if (n == 5 && memcmp(s, "metal", 5) == 0 && !jyt_tb.metal_available) {
      jyt_runtime_error("tensor: Device.metal() requested but Metal GPU backend is unavailable on this host");
      return 0;
    }
    if (n == 4 && memcmp(s, "cuda", 4) == 0 && !jyt_tb.cuda_available) {
      jyt_runtime_error("tensor: Device.cuda() requested but CUDA GPU backend is unavailable on this host");
      return 0;
    }
    if (!jyt_tensor_gpu_available()) {
      jyt_runtime_error("tensor: Device.gpu() requested but no GPU backend (Metal/CUDA) is available on this host");
      return 0;
    }
    *out = JYT_TENSOR_DEV_GPU;
    return 1;
  }
  jyt_runtime_error("tensor: unknown device (expected 'auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
  return 0;
}

static JytTensorStorage *jyt_tensor_storage_alloc(size_t count, uint8_t dtype, uint8_t device_pref, int zero_init) {
  size_t byte_len = 0u;
  if (!jyt_tensor_storage_byte_len_checked(count, dtype, &byte_len)) {
    jyt_runtime_error("tensor: allocation byte size overflows size_t");
    return NULL;
  }
  size_t alloc_len = byte_len > 0 ? byte_len : 64u;
  JytTensorStorage *st = (JytTensorStorage *)jyt_xmalloc(sizeof(JytTensorStorage));
  atomic_init(&st->refs, 1u);
  st->dtype = dtype;
  st->is_metal_shared = 0;
  st->count = count;
  st->byte_len = byte_len;
  st->data = NULL;
  st->mtl_buffer = NULL;
  st->q_group_size = 0;
  st->q_scales_count = 0;
  st->q_scales_byte_len = 0;
  st->q_scales = NULL;
  st->q_scales_mtl_buffer = NULL;
  st->q_scales_metal_shared = 0;

#if defined(__APPLE__)
  /* Zero-copy Unified Memory MTLBuffer backing for Metal-eligible f32/f16/bf16/quantized tensors.
   * Dynamically respects mtl_device.maxBufferLength and falls back cleanly to host memory if larger.
   * Defer GPU backend discovery completely when device_pref is CPU/SCALAR or dtype/size cannot use Metal. */
  int mtl_dtype_ok = (dtype == JYT_TENSOR_F32 || dtype == JYT_TENSOR_F16 ||
                      dtype == JYT_TENSOR_BF16 || dtype == JYT_TENSOR_QINT8 ||
                      dtype == JYT_TENSOR_QINT4);
  if (mtl_dtype_ok &&
      (device_pref == JYT_TENSOR_DEV_GPU ||
       (device_pref == JYT_TENSOR_DEV_AUTO && alloc_len >= 65536u))) {
    jyt_tensor_backends_ensure();
  }
  if (jyt_tb.metal_available && mtl_dtype_ok &&
      (device_pref == JYT_TENSOR_DEV_GPU ||
       (device_pref == JYT_TENSOR_DEV_AUTO && alloc_len >= 65536u))) {
    typedef void *(*ContentsFn)(void *, void *);
    void *buf = jyt_metal_new_shared_buffer(alloc_len);
    if (buf) {
      void *ptr = ((ContentsFn)jyt_tb.objc_msgSend_ptr)(buf, jyt_tb.sel_contents);
      if (ptr) {
        st->mtl_buffer = buf;
        st->data = ptr;
        st->is_metal_shared = 1;
        if (zero_init && byte_len > 0) memset(ptr, 0, byte_len);
        return st;
      }
      jyt_objc_release(buf);
    }
  }
#else
  (void)device_pref;
#endif

#if defined(_WIN32)
  st->data = _aligned_malloc((alloc_len + 63u) & ~(size_t)63u, 64u);
#else
  void *aligned = NULL;
  if (posix_memalign(&aligned, 64u, (alloc_len + 63u) & ~(size_t)63u) == 0) {
    st->data = aligned;
  }
#endif
  if (!st->data) {
    free(st);
    jyt_runtime_error("tensor: out of memory allocating aligned buffer");
    return NULL;
  }
  if (zero_init && byte_len > 0) memset(st->data, 0, byte_len);
  return st;
}

static int jyt_tensor_storage_alloc_qscales(JytTensorStorage *st, size_t scales_count, uint32_t group_size, uint8_t device_pref) {
  if (scales_count > (SIZE_MAX - 64u) / sizeof(uint16_t)) {
    jyt_runtime_error("tensor: quantized scale buffer size overflows size_t");
    return 0;
  }
  size_t byte_len = scales_count * sizeof(uint16_t);
  size_t alloc_len = byte_len > 0 ? byte_len : 64u;
  st->q_group_size = group_size;
  st->q_scales_count = scales_count;
  st->q_scales_byte_len = byte_len;
#if defined(__APPLE__)
  if (jyt_tb.metal_available && (device_pref == JYT_TENSOR_DEV_GPU || st->is_metal_shared)) {
    typedef void *(*ContentsFn)(void *, void *);
    void *buf = jyt_metal_new_shared_buffer(alloc_len);
    if (buf) {
      void *ptr = ((ContentsFn)jyt_tb.objc_msgSend_ptr)(buf, jyt_tb.sel_contents);
      if (ptr) {
        st->q_scales_mtl_buffer = buf;
        st->q_scales = (uint16_t *)ptr;
        st->q_scales_metal_shared = 1;
        return 1;
      }
      jyt_objc_release(buf);
    }
  }
#else
  (void)device_pref;
#endif
#if defined(_WIN32)
  st->q_scales = (uint16_t *)_aligned_malloc((alloc_len + 63u) & ~(size_t)63u, 64u);
#else
  void *aligned = NULL;
  if (posix_memalign(&aligned, 64u, (alloc_len + 63u) & ~(size_t)63u) == 0) {
    st->q_scales = (uint16_t *)aligned;
  }
#endif
  if (!st->q_scales) {
    jyt_runtime_error("tensor: out of memory allocating quantization scales");
    return 0;
  }
  return 1;
}

static inline void jyt_tensor_storage_retain(JytTensorStorage *st) {
  if (st) atomic_fetch_add_explicit(&st->refs, 1u, memory_order_relaxed);
}

static void jyt_tensor_storage_release(JytTensorStorage *st) {
  if (!st || atomic_fetch_sub_explicit(&st->refs, 1u, memory_order_acq_rel) != 1u) return;
#if defined(__APPLE__)
  if (st->is_metal_shared && st->mtl_buffer) {
    jyt_objc_release(st->mtl_buffer);
    st->mtl_buffer = NULL;
    st->data = NULL;
  }
  if (st->q_scales_metal_shared && st->q_scales_mtl_buffer) {
    jyt_objc_release(st->q_scales_mtl_buffer);
    st->q_scales_mtl_buffer = NULL;
    st->q_scales = NULL;
  }
#endif
  if (st->q_scales) {
#if defined(_WIN32)
    _aligned_free(st->q_scales);
#else
    free(st->q_scales);
#endif
    st->q_scales = NULL;
  }
  if (st->data) {
#if defined(_WIN32)
    _aligned_free(st->data);
#else
    free(st->data);
#endif
    st->data = NULL;
  }
  free(st);
}

static void jyt_tensor_retain(JytTensor *t) {
  if (t) atomic_fetch_add_explicit(&t->refs, 1u, memory_order_relaxed);
}

static void jyt_tensor_release(JytTensor *t) {
  if (!t || atomic_fetch_sub_explicit(&t->refs, 1u, memory_order_acq_rel) != 1u) return;
  jyt_tensor_storage_release(t->storage);
  free(t);
}

static inline double jyt_tensor_read_elem_f64(const JytTensor *t, size_t flat_idx) {
  if (t->dtype == JYT_TENSOR_F32) return (double)((const float *)t->storage->data)[flat_idx];
  if (t->dtype == JYT_TENSOR_F64) return ((const double *)t->storage->data)[flat_idx];
  if (t->dtype == JYT_TENSOR_F16) return (double)jyt_f16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  if (t->dtype == JYT_TENSOR_BF16) return (double)jyt_bf16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  return (double)((const int64_t *)t->storage->data)[flat_idx];
}

static inline void jyt_tensor_write_elem_f64(JytTensor *t, size_t flat_idx, double v) {
  if (t->dtype == JYT_TENSOR_F32) ((float *)t->storage->data)[flat_idx] = (float)v;
  else if (t->dtype == JYT_TENSOR_F64) ((double *)t->storage->data)[flat_idx] = v;
  else if (t->dtype == JYT_TENSOR_F16) ((uint16_t *)t->storage->data)[flat_idx] = jyt_f32_to_f16((float)v);
  else if (t->dtype == JYT_TENSOR_BF16) ((uint16_t *)t->storage->data)[flat_idx] = jyt_f32_to_bf16((float)v);
  else ((int64_t *)t->storage->data)[flat_idx] = (int64_t)v;
}

static inline int64_t jyt_tensor_read_elem_i64(const JytTensor *t, size_t flat_idx) {
  if (t->dtype == JYT_TENSOR_I64) return ((const int64_t *)t->storage->data)[flat_idx];
  if (t->dtype == JYT_TENSOR_F32) return (int64_t)((const float *)t->storage->data)[flat_idx];
  if (t->dtype == JYT_TENSOR_F16) return (int64_t)jyt_f16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  if (t->dtype == JYT_TENSOR_BF16) return (int64_t)jyt_bf16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  return (int64_t)((const double *)t->storage->data)[flat_idx];
}

static inline size_t jyt_tensor_logical_to_storage_index(const JytTensor *t, size_t linear) {
  if (t->is_contiguous) return t->offset + linear;
  size_t rem = linear;
  int64_t off = (int64_t)t->offset;
  for (int d = (int)t->ndim - 1; d >= 0; d--) {
    size_t dim = (size_t)t->shape[d];
    size_t coord = dim > 0 ? (rem % dim) : 0u;
    rem = dim > 0 ? (rem / dim) : 0u;
    off += (int64_t)coord * t->strides[d];
  }
  return (size_t)off;
}

static int jyt_tensor_check_contiguous(uint8_t ndim, const int64_t *shape, const int64_t *strides) {
  int64_t expected = 1;
  for (int d = (int)ndim - 1; d >= 0; d--) {
    if (shape[d] > 1 && strides[d] != expected) return 0;
    expected *= shape[d] > 0 ? shape[d] : 1;
  }
  return 1;
}

static int jyt_tensor_compute_row_major_strides(uint8_t ndim, const int64_t *shape, int64_t *strides, size_t *numel_out) {
  for (uint8_t i = 0; i < ndim; i++) {
    if (shape[i] == 0) {
      for (uint8_t j = 0; j < ndim; j++) strides[j] = 0;
      if (numel_out) *numel_out = 0u;
      return 1;
    }
  }
  size_t total = 1u;
  for (int d = (int)ndim - 1; d >= 0; d--) {
    if (total > (size_t)INT64_MAX) return 0;
    strides[d] = (int64_t)total;
    size_t dim = (size_t)shape[d];
    if (total > SIZE_MAX / dim) return 0;
    total *= dim;
  }
  if (numel_out) *numel_out = total;
  return 1;
}

static JytTensor *jyt_tensor_alloc_new_with_storage(uint8_t ndim, const int64_t *shape, uint8_t dtype,
                                                    uint8_t logical_dev, uint8_t storage_dev, int zero_init) {
  if (ndim > JYT_TENSOR_MAX_DIMS) {
    jyt_runtime_error("tensor: shape rank exceeds maximum (32)");
    return NULL;
  }
  int64_t strides[JYT_TENSOR_MAX_DIMS];
  size_t numel = 1u;
  for (uint8_t i = 0; i < ndim; i++) {
    if (shape[i] < 0) {
      jyt_runtime_error("tensor: shape dimensions must be non-negative");
      return NULL;
    }
  }
  if (!jyt_tensor_compute_row_major_strides(ndim, shape, strides, &numel)) {
    jyt_runtime_error("tensor: shape element count overflows size_t");
    return NULL;
  }
  JytTensorStorage *st = jyt_tensor_storage_alloc(numel, dtype, storage_dev, zero_init);
  if (!st) return NULL;
  JytTensor *t = (JytTensor *)jyt_xmalloc(sizeof(JytTensor));
  atomic_init(&t->refs, 1u);
  t->storage = st;
  t->dtype = dtype;
  t->device_pref = logical_dev;
  t->ndim = ndim;
  t->is_contiguous = 1;
  t->offset = 0;
  t->numel = numel;
  for (uint8_t i = 0; i < ndim; i++) {
    t->shape[i] = shape[i];
    t->strides[i] = strides[i];
  }
  for (uint8_t i = ndim; i < JYT_TENSOR_MAX_DIMS; i++) {
    t->shape[i] = 0;
    t->strides[i] = 0;
  }
  return t;
}

static JytTensor *jyt_tensor_alloc_new(uint8_t ndim, const int64_t *shape, uint8_t dtype, uint8_t device_pref, int zero_init) {
  return jyt_tensor_alloc_new_with_storage(ndim, shape, dtype, device_pref, device_pref, zero_init);
}

static JytTensor *jyt_tensor_make_contiguous_copy(const JytTensor *src, uint8_t target_dtype, uint8_t target_dev) {
  JytTensor *dst = jyt_tensor_alloc_new(src->ndim, src->shape, target_dtype, target_dev, 0);
  if (!dst) return NULL;
  size_t n = src->numel;
  if (n == 0) return dst;
  if (jyt_tensor_is_quant_dtype(src->dtype) && src->dtype == target_dtype) {
    if (!jyt_tensor_storage_alloc_qscales(dst->storage, src->storage->q_scales_count, src->storage->q_group_size, target_dev)) {
      jyt_tensor_release(dst);
      return NULL;
    }
    if (dst->storage->byte_len > 0) memcpy(dst->storage->data, src->storage->data, dst->storage->byte_len);
    if (dst->storage->q_scales_byte_len > 0) memcpy(dst->storage->q_scales, src->storage->q_scales, dst->storage->q_scales_byte_len);
    return dst;
  }
  if (src->is_contiguous && src->dtype == target_dtype) {
    size_t es = jyt_tensor_dtype_size(target_dtype);
    memcpy(dst->storage->data, (const char *)src->storage->data + src->offset * es, n * es);
    return dst;
  }
  if (target_dtype == JYT_TENSOR_F32) {
    float *out = (float *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = (float)jyt_tensor_read_elem_f64(src, jyt_tensor_logical_to_storage_index(src, i));
    }
  } else if (target_dtype == JYT_TENSOR_F64) {
    double *out = (double *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = jyt_tensor_read_elem_f64(src, jyt_tensor_logical_to_storage_index(src, i));
    }
  } else if (target_dtype == JYT_TENSOR_F16) {
    uint16_t *out = (uint16_t *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = jyt_f32_to_f16((float)jyt_tensor_read_elem_f64(src, jyt_tensor_logical_to_storage_index(src, i)));
    }
  } else if (target_dtype == JYT_TENSOR_BF16) {
    uint16_t *out = (uint16_t *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = jyt_f32_to_bf16((float)jyt_tensor_read_elem_f64(src, jyt_tensor_logical_to_storage_index(src, i)));
    }
  } else {
    int64_t *out = (int64_t *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = jyt_tensor_read_elem_i64(src, jyt_tensor_logical_to_storage_index(src, i));
    }
  }
  return dst;
}

static inline int jyt_tensor_all_finite_f32(const float *p, size_t n) {
  size_t i = 0u;
#if defined(__ARM_NEON) || defined(__aarch64__)
  const uint32x4_t mask = vdupq_n_u32(0x7F800000u);
  uint32x4_t b0 = vdupq_n_u32(0u), b1 = vdupq_n_u32(0u);
  uint32x4_t b2 = vdupq_n_u32(0u), b3 = vdupq_n_u32(0u);
  for (; i + 16u <= n; i += 16u) {
    uint32_t t0[4], t1[4], t2[4], t3[4];
    memcpy(t0, p + i, 16u);
    memcpy(t1, p + i + 4u, 16u);
    memcpy(t2, p + i + 8u, 16u);
    memcpy(t3, p + i + 12u, 16u);
    b0 = vorrq_u32(b0, vceqq_u32(vandq_u32(vld1q_u32(t0), mask), mask));
    b1 = vorrq_u32(b1, vceqq_u32(vandq_u32(vld1q_u32(t1), mask), mask));
    b2 = vorrq_u32(b2, vceqq_u32(vandq_u32(vld1q_u32(t2), mask), mask));
    b3 = vorrq_u32(b3, vceqq_u32(vandq_u32(vld1q_u32(t3), mask), mask));
  }
  uint32x4_t badv = vorrq_u32(vorrq_u32(b0, b1), vorrq_u32(b2, b3));
  uint32_t bad = vmaxvq_u32(badv);
#elif defined(__x86_64__)
  const __m128i mask = _mm_set1_epi32(0x7F800000);
  __m128i b0 = _mm_setzero_si128(), b1 = _mm_setzero_si128();
  __m128i b2 = _mm_setzero_si128(), b3 = _mm_setzero_si128();
  for (; i + 16u <= n; i += 16u) {
    __m128i v0 = _mm_loadu_si128((const __m128i *)(const void *)(p + i));
    __m128i v1 = _mm_loadu_si128((const __m128i *)(const void *)(p + i + 4u));
    __m128i v2 = _mm_loadu_si128((const __m128i *)(const void *)(p + i + 8u));
    __m128i v3 = _mm_loadu_si128((const __m128i *)(const void *)(p + i + 12u));
    b0 = _mm_or_si128(b0, _mm_cmpeq_epi32(_mm_and_si128(v0, mask), mask));
    b1 = _mm_or_si128(b1, _mm_cmpeq_epi32(_mm_and_si128(v1, mask), mask));
    b2 = _mm_or_si128(b2, _mm_cmpeq_epi32(_mm_and_si128(v2, mask), mask));
    b3 = _mm_or_si128(b3, _mm_cmpeq_epi32(_mm_and_si128(v3, mask), mask));
  }
  __m128i badv = _mm_or_si128(_mm_or_si128(b0, b1), _mm_or_si128(b2, b3));
  uint32_t bad = (uint32_t)_mm_movemask_epi8(badv);
#else
  uint32_t bad = 0u;
  for (; i + 4u <= n; i += 4u) {
    uint32_t u0 = 0u, u1 = 0u, u2 = 0u, u3 = 0u;
    memcpy(&u0, p + i, 4u);
    memcpy(&u1, p + i + 1u, 4u);
    memcpy(&u2, p + i + 2u, 4u);
    memcpy(&u3, p + i + 3u, 4u);
    bad |= (uint32_t)((u0 & 0x7F800000u) == 0x7F800000u) |
           (uint32_t)((u1 & 0x7F800000u) == 0x7F800000u) |
           (uint32_t)((u2 & 0x7F800000u) == 0x7F800000u) |
           (uint32_t)((u3 & 0x7F800000u) == 0x7F800000u);
  }
#endif
  for (; i < n; i++) {
    uint32_t u = 0u;
    memcpy(&u, p + i, sizeof(u));
    bad |= (uint32_t)((u & 0x7F800000u) == 0x7F800000u);
  }
  return bad == 0u;
}

static inline int jyt_tensor_all_finite_f64(const double *p, size_t n) {
  size_t i = 0u;
#if defined(__ARM_NEON) || defined(__aarch64__)
  const uint64x2_t mask = vdupq_n_u64(0x7FF0000000000000ULL);
  uint64x2_t b0 = vdupq_n_u64(0u), b1 = vdupq_n_u64(0u);
  uint64x2_t b2 = vdupq_n_u64(0u), b3 = vdupq_n_u64(0u);
  for (; i + 8u <= n; i += 8u) {
    uint64_t t0[2], t1[2], t2[2], t3[2];
    memcpy(t0, p + i, 16u);
    memcpy(t1, p + i + 2u, 16u);
    memcpy(t2, p + i + 4u, 16u);
    memcpy(t3, p + i + 6u, 16u);
    b0 = vorrq_u64(b0, vceqq_u64(vandq_u64(vld1q_u64(t0), mask), mask));
    b1 = vorrq_u64(b1, vceqq_u64(vandq_u64(vld1q_u64(t1), mask), mask));
    b2 = vorrq_u64(b2, vceqq_u64(vandq_u64(vld1q_u64(t2), mask), mask));
    b3 = vorrq_u64(b3, vceqq_u64(vandq_u64(vld1q_u64(t3), mask), mask));
  }
  uint64x2_t badv = vorrq_u64(vorrq_u64(b0, b1), vorrq_u64(b2, b3));
  uint64_t bad = vgetq_lane_u64(badv, 0) | vgetq_lane_u64(badv, 1);
#else
  uint64_t bad = 0u;
  for (; i + 4u <= n; i += 4u) {
    uint64_t u0 = 0u, u1 = 0u, u2 = 0u, u3 = 0u;
    memcpy(&u0, p + i, 8u);
    memcpy(&u1, p + i + 1u, 8u);
    memcpy(&u2, p + i + 2u, 8u);
    memcpy(&u3, p + i + 3u, 8u);
    bad |= (uint64_t)((u0 & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) |
           (uint64_t)((u1 & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) |
           (uint64_t)((u2 & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) |
           (uint64_t)((u3 & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL);
  }
#endif
  for (; i < n; i++) {
    uint64_t u = 0u;
    memcpy(&u, p + i, sizeof(u));
    bad |= (uint64_t)((u & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL);
  }
  return bad == 0u;
}

static inline int jyt_tensor_all_finite_u16_mask(const uint16_t *p, size_t n, uint16_t exp_mask) {
  size_t i = 0u;
#if defined(__ARM_NEON) || defined(__aarch64__)
  const uint16x8_t mask = vdupq_n_u16(exp_mask);
  uint16x8_t b0 = vdupq_n_u16(0u), b1 = vdupq_n_u16(0u);
  uint16x8_t b2 = vdupq_n_u16(0u), b3 = vdupq_n_u16(0u);
  for (; i + 32u <= n; i += 32u) {
    b0 = vorrq_u16(b0, vceqq_u16(vandq_u16(vld1q_u16(p + i), mask), mask));
    b1 = vorrq_u16(b1, vceqq_u16(vandq_u16(vld1q_u16(p + i + 8u), mask), mask));
    b2 = vorrq_u16(b2, vceqq_u16(vandq_u16(vld1q_u16(p + i + 16u), mask), mask));
    b3 = vorrq_u16(b3, vceqq_u16(vandq_u16(vld1q_u16(p + i + 24u), mask), mask));
  }
  uint16x8_t badv = vorrq_u16(vorrq_u16(b0, b1), vorrq_u16(b2, b3));
  uint32_t bad = vmaxvq_u16(badv);
#elif defined(__x86_64__)
  const __m128i mask = _mm_set1_epi16((short)exp_mask);
  __m128i b0 = _mm_setzero_si128(), b1 = _mm_setzero_si128();
  __m128i b2 = _mm_setzero_si128(), b3 = _mm_setzero_si128();
  for (; i + 32u <= n; i += 32u) {
    __m128i v0 = _mm_loadu_si128((const __m128i *)(const void *)(p + i));
    __m128i v1 = _mm_loadu_si128((const __m128i *)(const void *)(p + i + 8u));
    __m128i v2 = _mm_loadu_si128((const __m128i *)(const void *)(p + i + 16u));
    __m128i v3 = _mm_loadu_si128((const __m128i *)(const void *)(p + i + 24u));
    b0 = _mm_or_si128(b0, _mm_cmpeq_epi16(_mm_and_si128(v0, mask), mask));
    b1 = _mm_or_si128(b1, _mm_cmpeq_epi16(_mm_and_si128(v1, mask), mask));
    b2 = _mm_or_si128(b2, _mm_cmpeq_epi16(_mm_and_si128(v2, mask), mask));
    b3 = _mm_or_si128(b3, _mm_cmpeq_epi16(_mm_and_si128(v3, mask), mask));
  }
  __m128i badv = _mm_or_si128(_mm_or_si128(b0, b1), _mm_or_si128(b2, b3));
  uint32_t bad = (uint32_t)_mm_movemask_epi8(badv);
#else
  uint32_t bad = 0u;
#endif
  for (; i < n; i++) {
    bad |= (uint32_t)((p[i] & exp_mask) == exp_mask);
  }
  return bad == 0u;
}

static int jyt_tensor_check_finite_buffer(const JytTensor *t) {
  if (t->dtype == JYT_TENSOR_I64 || t->numel == 0) return 1;
  if (jyt_tensor_is_quant_dtype(t->dtype)) {
    if (!jyt_tensor_all_finite_u16_mask(t->storage->q_scales, t->storage->q_scales_count, 0x7C00u)) {
      jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: quantized scale is infinity or NaN");
      return 0;
    }
    return 1;
  }
  if (t->is_contiguous) {
    if (t->dtype == JYT_TENSOR_F32) {
      const float *p = (const float *)t->storage->data + t->offset;
      if (!jyt_tensor_all_finite_f32(p, t->numel)) {
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: float32 operation produced infinity or NaN");
        return 0;
      }
      return 1;
    }
    if (t->dtype == JYT_TENSOR_F16) {
      const uint16_t *p = (const uint16_t *)t->storage->data + t->offset;
      if (!jyt_tensor_all_finite_u16_mask(p, t->numel, 0x7C00u)) {
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: float16 operation produced infinity or NaN");
        return 0;
      }
      return 1;
    }
    if (t->dtype == JYT_TENSOR_BF16) {
      const uint16_t *p = (const uint16_t *)t->storage->data + t->offset;
      if (!jyt_tensor_all_finite_u16_mask(p, t->numel, 0x7F80u)) {
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: bfloat16 operation produced infinity or NaN");
        return 0;
      }
      return 1;
    }
    const double *p = (const double *)t->storage->data + t->offset;
    if (!jyt_tensor_all_finite_f64(p, t->numel)) {
      jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: float64 operation produced infinity or NaN");
      return 0;
    }
    return 1;
  }
  for (size_t i = 0; i < t->numel; i++) {
    double v = jyt_tensor_read_elem_f64(t, jyt_tensor_logical_to_storage_index(t, i));
    if (!isfinite(v)) {
      jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: floating-point operation produced infinity or NaN");
      return 0;
    }
  }
  return 1;
}

/* ----------------------------------------------------------------------------
 * JytRtTensorOps vtable (equal, to_cstr, append_json)
 * ---------------------------------------------------------------------------- */

static int jyt_tensor_equal(JytValue left, JytValue right) {
  const JytTensor *a = left.as.tensor_value;
  const JytTensor *b = right.as.tensor_value;
  if (a == b) return 1;
  if (!a || !b) return 0;
  if (a->ndim != b->ndim || a->numel != b->numel || a->dtype != b->dtype) return 0;
  for (uint8_t d = 0; d < a->ndim; d++) {
    if (a->shape[d] != b->shape[d]) return 0;
  }
  if (jyt_tensor_is_quant_dtype(a->dtype)) {
    if (a->storage->q_group_size != b->storage->q_group_size ||
        a->storage->byte_len != b->storage->byte_len ||
        a->storage->q_scales_byte_len != b->storage->q_scales_byte_len) return 0;
    if (a->storage->byte_len > 0 && memcmp(a->storage->data, b->storage->data, a->storage->byte_len) != 0) return 0;
    if (a->storage->q_scales_byte_len > 0 && memcmp(a->storage->q_scales, b->storage->q_scales, a->storage->q_scales_byte_len) != 0) return 0;
    return 1;
  }
  if (a->is_contiguous && b->is_contiguous && a->dtype == b->dtype) {
    if (a->dtype == JYT_TENSOR_I64) {
      const int64_t *pa = (const int64_t *)a->storage->data + a->offset;
      const int64_t *pb = (const int64_t *)b->storage->data + b->offset;
      return a->numel == 0 || memcmp(pa, pb, a->numel * sizeof(int64_t)) == 0;
    }
    if (a->dtype == JYT_TENSOR_F32) {
      const float *pa = (const float *)a->storage->data + a->offset;
      const float *pb = (const float *)b->storage->data + b->offset;
      for (size_t i = 0; i < a->numel; i++) if (pa[i] != pb[i]) return 0;
      return 1;
    }
    if (a->dtype == JYT_TENSOR_F16 || a->dtype == JYT_TENSOR_BF16) {
      const uint16_t *pa = (const uint16_t *)a->storage->data + a->offset;
      const uint16_t *pb = (const uint16_t *)b->storage->data + b->offset;
      for (size_t i = 0; i < a->numel; i++) {
        float va = (a->dtype == JYT_TENSOR_F16) ? jyt_f16_to_f32(pa[i]) : jyt_bf16_to_f32(pa[i]);
        float vb = (b->dtype == JYT_TENSOR_F16) ? jyt_f16_to_f32(pb[i]) : jyt_bf16_to_f32(pb[i]);
        if (va != vb) return 0;
      }
      return 1;
    }
    const double *pa = (const double *)a->storage->data + a->offset;
    const double *pb = (const double *)b->storage->data + b->offset;
    for (size_t i = 0; i < a->numel; i++) if (pa[i] != pb[i]) return 0;
    return 1;
  }
  for (size_t i = 0; i < a->numel; i++) {
    size_t ia = jyt_tensor_logical_to_storage_index(a, i);
    size_t ib = jyt_tensor_logical_to_storage_index(b, i);
    if (a->dtype == JYT_TENSOR_I64) {
      if (jyt_tensor_read_elem_i64(a, ia) != jyt_tensor_read_elem_i64(b, ib)) return 0;
    } else {
      if (jyt_tensor_read_elem_f64(a, ia) != jyt_tensor_read_elem_f64(b, ib)) return 0;
    }
  }
  return 1;
}

static char *jyt_tensor_to_cstr(JytTensor *t) {
  if (!t) return jyt_strdup("#<tensor nil>");
  char buf[512];
  int pos = snprintf(buf, sizeof(buf), "#<tensor shape=[");
  for (uint8_t d = 0; d < t->ndim && pos < (int)sizeof(buf) - 48; d++) {
    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s%lld", d ? "," : "", (long long)t->shape[d]);
  }
  snprintf(buf + pos, sizeof(buf) - (size_t)pos, "] dtype=%s device=%s>",
           jyt_tensor_dtype_name(t->dtype), jyt_tensor_device_name(t->device_pref));
  return jyt_strdup(buf);
}

static void jyt_tensor_append_json_rec(JytBuffer *buf, const JytTensor *t, uint8_t dim, size_t base_off) {
  char num[64];
  if (dim == t->ndim) {
    if (t->dtype == JYT_TENSOR_I64) {
      snprintf(num, sizeof(num), "%lld", (long long)((const int64_t *)t->storage->data)[base_off]);
      jyt_buffer_append(buf, num);
    } else {
      double v = jyt_tensor_read_elem_f64(t, base_off);
      if (!jyt_format_double_shortest(num, sizeof(num), v)) {
        jyt_buffer_append(buf, "null");
      } else {
        jyt_buffer_append(buf, num);
      }
    }
    return;
  }
  jyt_buffer_append_char(buf, '[');
  int64_t n = t->shape[dim];
  int64_t stride = t->strides[dim];
  for (int64_t i = 0; i < n; i++) {
    if (i > 0) jyt_buffer_append_char(buf, ',');
    jyt_tensor_append_json_rec(buf, t, (uint8_t)(dim + 1), (size_t)((int64_t)base_off + i * stride));
  }
  jyt_buffer_append_char(buf, ']');
}

static void jyt_tensor_append_json(JytBuffer *buffer, JytTensor *tensor, int canonical) {
  (void)canonical;
  if (!tensor) { jyt_buffer_append(buffer, "null"); return; }
  jyt_tensor_append_json_rec(buffer, tensor, 0, tensor->offset);
}

static const JytRtTensorOps jyt_rt_tensor_ops_table = {
  jyt_tensor_retain,
  jyt_tensor_release,
  jyt_tensor_equal,
  jyt_tensor_to_cstr,
  jyt_tensor_append_json
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void jyt_tensor_ensure_ops(void) {
  if (__builtin_expect(jyt_rt_tensor_ops == NULL, 0)) {
    jyt_rt_tensor_ops = &jyt_rt_tensor_ops_table;
  }
}

static JytValue jyt_tensor_value_take(JytTensor *t) {
  jyt_tensor_ensure_ops();
  JytValue out;
  memset(&out, 0, sizeof(out));
  if (!t) return out;
  out.kind = JYT_TENSOR;
  out.as.tensor_value = t;
  return out;
}

static JytTensor *jyt_tensor_require(JytValue *v, const char *op) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind != JYT_TENSOR || !v->as.tensor_value) {
    char msg[160];
    snprintf(msg, sizeof(msg), "tensor.%s expects a Tensor", op);
    jyt_runtime_error(msg);
    return NULL;
  }
  return v->as.tensor_value;
}

static int jyt_tensor_extract_number_f64(const JytValue *v, double *out) {
  if (!v) return 0;
  if (((uintptr_t)v & 1u) != 0u) {
    *out = (double)jyt_mi_decode_inline(v);
    return 1;
  }
  if (v->kind == JYT_FLOAT) {
    if (!isfinite(v->as.float_value)) {
      jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor: non-finite Float input");
      return 0;
    }
    *out = v->as.float_value;
    return 1;
  }
  if (v->kind == JYT_INT) {
    *out = (double)v->as.int_value;
    return 1;
  }
  return 0;
}

static int jyt_tensor_extract_i64(const JytValue *v, int64_t *out) {
  if (!v) return 0;
  if (((uintptr_t)v & 1u) != 0u) {
    *out = jyt_mi_decode_inline(v);
    return 1;
  }
  if (v->kind == JYT_INT) { *out = (int64_t)v->as.int_value; return 1; }
  if (v->kind == JYT_FLOAT) { *out = (int64_t)v->as.float_value; return 1; }
  return 0;
}

static int jyt_tensor_parse_shape(JytValue *shape_val, uint8_t *ndim_out, int64_t *shape_out) {
  if (!shape_val || ((uintptr_t)shape_val & 1u) != 0u || shape_val->kind != JYT_ARRAY || !shape_val->as.array_value) {
    jyt_runtime_error("tensor: shape must be an Array of non-negative integers");
    return 0;
  }
  JytJsonArray *arr = shape_val->as.array_value;
  if (arr->count > JYT_TENSOR_MAX_DIMS) {
    jyt_runtime_error("tensor: shape rank exceeds maximum (32)");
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
        jyt_runtime_error("tensor: shape elements must be integers");
        return 0;
      }
      d = (int64_t)elem.as.int_value;
    } else {
      jyt_runtime_error("tensor: shape elements must be integers");
      return 0;
    }
    if (d < 0) {
      jyt_runtime_error("tensor: shape dimension cannot be negative");
      return 0;
    }
    shape_out[i] = d;
  }
  *ndim_out = (uint8_t)arr->count;
  return 1;
}


#include "pal_tensor_policy.inc"
#include "pal_tensor_metal_cuda.inc"
#include "pal_tensor_matmul.inc"
#include "pal_tensor_api.inc"
#include "pal_tensor_ops.inc"
#include "pal_tensor_graph.inc"

#endif /* JYT_RT_IN_TENSOR */
