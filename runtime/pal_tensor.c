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
  atomic_int metal_mps_warm;
  atomic_int metal_graph_warm;
  atomic_size_t metal_auto_heavy_calls;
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
  atomic_int cuda_warm;
#endif
} JytTensorBackends;

static JytTensorBackends jyt_tb;
static pthread_once_t jyt_tb_once = PTHREAD_ONCE_INIT;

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

static void jyt_tensor_backends_init_impl(void) {
  memset(&jyt_tb, 0, sizeof(jyt_tb));
  snprintf(jyt_tb.gpu_name, sizeof(jyt_tb.gpu_name), "%s", "none");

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
}

static inline void jyt_tensor_backends_ensure(void) {
  pthread_once(&jyt_tb_once, jyt_tensor_backends_init_impl);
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

static int jyt_tensor_apply_env_device_override(uint8_t *dev_io, int *env_forced_out) {
  *env_forced_out = 0;
  if (*dev_io != JYT_TENSOR_DEV_AUTO) return 1;
  const char *env = getenv("JYT_TENSOR_DEVICE");
  if (!env || !env[0] || strcmp(env, "auto") == 0) return 1;
  if (strcmp(env, "cpu") == 0) {
    *dev_io = JYT_TENSOR_DEV_CPU;
    *env_forced_out = 1;
    return 1;
  }
  if (strcmp(env, "scalar") == 0) {
    *dev_io = JYT_TENSOR_DEV_SCALAR;
    *env_forced_out = 1;
    return 1;
  }
  if (strcmp(env, "gpu") == 0 || strcmp(env, "metal") == 0 || strcmp(env, "cuda") == 0) {
    jyt_tensor_backends_ensure();
    if (strcmp(env, "metal") == 0 && !jyt_tb.metal_available) {
      jyt_runtime_error("tensor: JYT_TENSOR_DEVICE=metal requested but Metal GPU backend is unavailable on this host");
      return 0;
    }
    if (strcmp(env, "cuda") == 0 && !jyt_tb.cuda_available) {
      jyt_runtime_error("tensor: JYT_TENSOR_DEVICE=cuda requested but CUDA GPU backend is unavailable on this host");
      return 0;
    }
    if (!jyt_tensor_gpu_available()) {
      jyt_runtime_error("tensor: JYT_TENSOR_DEVICE=gpu requested but no GPU backend (Metal/CUDA) is available on this host");
      return 0;
    }
    *dev_io = JYT_TENSOR_DEV_GPU;
    *env_forced_out = 1;
    return 1;
  }
  jyt_runtime_error("tensor: invalid JYT_TENSOR_DEVICE (expected 'auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
  return 0;
}

static JytTensorStorage *jyt_tensor_storage_alloc(size_t count, uint8_t dtype, uint8_t device_pref, int zero_init) {
  jyt_tensor_backends_ensure();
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
   * Dynamically respects mtl_device.maxBufferLength and falls back cleanly to host memory if larger. */
  int mtl_dtype_ok = (dtype == JYT_TENSOR_F32 || dtype == JYT_TENSOR_F16 ||
                      dtype == JYT_TENSOR_BF16 || dtype == JYT_TENSOR_QINT8 ||
                      dtype == JYT_TENSOR_QINT4);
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

/* ----------------------------------------------------------------------------
 * GEMM Kernels: Scalar C11, Cache-Blocked CPU, Accelerate AMX / OpenBLAS,
 * Metal 4 MPS (Zero-Copy Unified Memory), and CUDA cuBLAS
 * ---------------------------------------------------------------------------- */

static void jyt_gemm_f32_scalar(const float *A, int transA, int lda,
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

static void jyt_gemm_f64_scalar(const double *A, int transA, int lda,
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

static void jyt_gemm_i64_cpu(const int64_t *A, int transA, int lda,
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
static void jyt_gemm_f32_blocked(const float * restrict A, int transA, int lda,
                                 const float * restrict B, int transB, int ldb,
                                 float * restrict C, int ldc, int M, int N, int K, float alpha) {
  if (transA || transB) {
    jyt_gemm_f32_scalar(A, transA, lda, B, transB, ldb, C, ldc, M, N, K, alpha);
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

static void jyt_gemm_f64_blocked(const double * restrict A, int transA, int lda,
                                 const double * restrict B, int transB, int ldb,
                                 double * restrict C, int ldc, int M, int N, int K, double alpha) {
  if (transA || transB) {
    jyt_gemm_f64_scalar(A, transA, lda, B, transB, ldb, C, ldc, M, N, K, alpha);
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

static pthread_once_t jyt_mtl_shaders_once = PTHREAD_ONCE_INIT;
static pthread_once_t jyt_mtl_finite_once = PTHREAD_ONCE_INIT;

static const char jyt_mtl_shader_src[] =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"\n"
"struct BinopParams { ulong n; ulong b_mod; uint op; uint _pad; };\n"
"kernel void jyt_elem_binop_f32(\n"
"    device const float* a [[buffer(0)]], device const float* b [[buffer(1)]],\n"
"    device float* out [[buffer(2)]], constant BinopParams& p [[buffer(3)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    float av = a[i];\n"
"    float bv = b[i % p.b_mod];\n"
"    out[i] = (p.op == 0u) ? (av + bv) : ((p.op == 1u) ? (av - bv) : (av * bv));\n"
"  }\n"
"}\n"
"kernel void jyt_elem_binop_f16(\n"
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
"kernel void jyt_elem_scale_f32(\n"
"    device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"    constant ScaleParams& p [[buffer(2)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    out[i] = a[i] * p.scalar;\n"
"  }\n"
"}\n"
"kernel void jyt_elem_scale_f16(\n"
"    device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"    constant ScaleParams& p [[buffer(2)]],\n"
"    uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < p.n; i += ulong(grid_n)) {\n"
"    out[i] = half(float(a[i]) * p.scalar);\n"
"  }\n"
"}\n"
"\n"
"kernel void jyt_relu_f32(device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = a[i];\n"
"    out[i] = x > 0.0f ? x : 0.0f;\n"
"  }\n"
"}\n"
"kernel void jyt_relu_f16(device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    half x = a[i];\n"
"    out[i] = x > half(0.0h) ? x : half(0.0h);\n"
"  }\n"
"}\n"
"\n"
"kernel void jyt_gelu_f32(device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = a[i];\n"
"    float u = clamp(0.7978845608f * (x + 0.044715f * x * x * x), -15.0f, 15.0f);\n"
"    out[i] = 0.5f * x * (1.0f + tanh(u));\n"
"  }\n"
"}\n"
"kernel void jyt_gelu_f16(device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = float(a[i]);\n"
"    float u = clamp(0.7978845608f * (x + 0.044715f * x * x * x), -15.0f, 15.0f);\n"
"    out[i] = half(0.5f * x * (1.0f + tanh(u)));\n"
"  }\n"
"}\n"
"\n"
"kernel void jyt_silu_f32(device const float* a [[buffer(0)]], device float* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = a[i];\n"
"    out[i] = (x < -80.0f) ? 0.0f : (x / (1.0f + exp(-x)));\n"
"  }\n"
"}\n"
"kernel void jyt_silu_f16(device const half* a [[buffer(0)]], device half* out [[buffer(1)]],\n"
"                         constant ulong& n [[buffer(2)]],\n"
"                         uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float x = float(a[i]);\n"
"    out[i] = half((x < -80.0f) ? 0.0f : (x / (1.0f + exp(-x))));\n"
"  }\n"
"}\n"
"\n"
"kernel void jyt_swiglu_f32(device const float* gate [[buffer(0)]], device const float* up [[buffer(1)]],\n"
"                           device float* out [[buffer(2)]], constant ulong& n [[buffer(3)]],\n"
"                           uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    float g = gate[i];\n"
"    float sg = (g < -80.0f) ? 0.0f : (g / (1.0f + exp(-g)));\n"
"    out[i] = sg * up[i];\n"
"  }\n"
"}\n"
"kernel void jyt_swiglu_f16(device const half* gate [[buffer(0)]], device const half* up [[buffer(1)]],\n"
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
"kernel void jyt_rms_norm_f32(\n"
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
"kernel void jyt_rms_norm_f16(\n"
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
"kernel void jyt_layer_norm_f32(\n"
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
"kernel void jyt_layer_norm_f16(\n"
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
"kernel void jyt_layer_norm_res_f32(\n"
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
"kernel void jyt_layer_norm_res_f16(\n"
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
"kernel void jyt_softmax_f32(\n"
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
"kernel void jyt_softmax_f16(\n"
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
"kernel void jyt_adamw_step_f32(\n"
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
"kernel void jyt_flash_attn_f32(\n"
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
"kernel void jyt_flash_attn_f16(\n"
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
"kernel void jyt_matmul_qint8_f32(\n"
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
"kernel void jyt_matmul_qint4_f32(\n"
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
"kernel void jyt_dequant_qint8_f32(\n"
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
"kernel void jyt_dequant_qint4_f32(\n"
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
"kernel void jyt_bf16_to_f32(device const ushort* src [[buffer(0)]], device float* dst [[buffer(1)]],\n"
"                            constant ulong& n [[buffer(2)]],\n"
"                            uint gid [[thread_position_in_grid]], uint grid_n [[threads_per_grid]]) {\n"
"  for (ulong i = ulong(gid); i < n; i += ulong(grid_n)) {\n"
"    dst[i] = as_type<float>(uint(src[i]) << 16u);\n"
"  }\n"
"}\n"
"kernel void jyt_f32_to_bf16(device const float* src [[buffer(0)]], device ushort* dst [[buffer(1)]],\n"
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
"kernel void jyt_gemm_f32(\n"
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
"kernel void jyt_gemm_f16(\n"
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

static void *jyt_metal_make_pso(void *lib, const char *fn_name) {
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewFnFn)(void *, void *, void *);
  typedef void *(*NewPsoFn)(void *, void *, void *, void **);
  void *ns_name = ((StrFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_nsstring, jyt_tb.sel_stringWithUTF8String, fn_name);
  if (!ns_name) return NULL;
  void *fn = ((NewFnFn)jyt_tb.objc_msgSend_ptr)(lib, jyt_tb.sel_newFunctionWithName, ns_name);
  if (!fn) return NULL;
  void *err = NULL;
  void *pso = ((NewPsoFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_device, jyt_tb.sel_newComputePipelineState, fn, &err);
  jyt_objc_release(fn);
  return pso;
}

static void jyt_metal_shaders_init_impl(void) {
  if (!jyt_tb.metal_available || !jyt_tb.cls_nsstring || !jyt_tb.sel_newLibraryWithSource) return;
  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  void *ns_src = ((StrFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_nsstring, jyt_tb.sel_stringWithUTF8String, jyt_mtl_shader_src);
  void *err = NULL;
  void *lib = ns_src ? ((NewLibFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_device, jyt_tb.sel_newLibraryWithSource, ns_src, NULL, &err) : NULL;
  if (!lib && err) {
    void *sel_ld = jyt_tb.sel_registerName("localizedDescription");
    typedef void *(*ObjNoArgFn)(void *, void *);
    typedef const char *(*CstrFn)(void *, void *);
    void *desc = sel_ld ? ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(err, sel_ld) : NULL;
    const char *cstr = desc ? ((CstrFn)jyt_tb.objc_msgSend_ptr)(desc, jyt_tb.sel_utf8String) : NULL;
    if (cstr) fprintf(stderr, "hey metal shader compile error: %s\n", cstr);
  }
  if (lib) {
    jyt_tb.pso_binop_f32 = jyt_metal_make_pso(lib, "jyt_elem_binop_f32");
    jyt_tb.pso_binop_f16 = jyt_metal_make_pso(lib, "jyt_elem_binop_f16");
    jyt_tb.pso_scale_f32 = jyt_metal_make_pso(lib, "jyt_elem_scale_f32");
    jyt_tb.pso_scale_f16 = jyt_metal_make_pso(lib, "jyt_elem_scale_f16");
    jyt_tb.pso_relu_f32 = jyt_metal_make_pso(lib, "jyt_relu_f32");
    jyt_tb.pso_relu_f16 = jyt_metal_make_pso(lib, "jyt_relu_f16");
    jyt_tb.pso_gelu_f32 = jyt_metal_make_pso(lib, "jyt_gelu_f32");
    jyt_tb.pso_gelu_f16 = jyt_metal_make_pso(lib, "jyt_gelu_f16");
    jyt_tb.pso_silu_f32 = jyt_metal_make_pso(lib, "jyt_silu_f32");
    jyt_tb.pso_silu_f16 = jyt_metal_make_pso(lib, "jyt_silu_f16");
    jyt_tb.pso_swiglu_f32 = jyt_metal_make_pso(lib, "jyt_swiglu_f32");
    jyt_tb.pso_swiglu_f16 = jyt_metal_make_pso(lib, "jyt_swiglu_f16");
    jyt_tb.pso_rms_norm_f32 = jyt_metal_make_pso(lib, "jyt_rms_norm_f32");
    jyt_tb.pso_rms_norm_f16 = jyt_metal_make_pso(lib, "jyt_rms_norm_f16");
    jyt_tb.pso_layer_norm_f32 = jyt_metal_make_pso(lib, "jyt_layer_norm_f32");
    jyt_tb.pso_layer_norm_f16 = jyt_metal_make_pso(lib, "jyt_layer_norm_f16");
    jyt_tb.pso_layer_norm_res_f32 = jyt_metal_make_pso(lib, "jyt_layer_norm_res_f32");
    jyt_tb.pso_layer_norm_res_f16 = jyt_metal_make_pso(lib, "jyt_layer_norm_res_f16");
    jyt_tb.pso_softmax_f32 = jyt_metal_make_pso(lib, "jyt_softmax_f32");
    jyt_tb.pso_softmax_f16 = jyt_metal_make_pso(lib, "jyt_softmax_f16");
    jyt_tb.pso_adamw_f32 = jyt_metal_make_pso(lib, "jyt_adamw_step_f32");
    jyt_tb.pso_flash_attn_f32 = jyt_metal_make_pso(lib, "jyt_flash_attn_f32");
    jyt_tb.pso_flash_attn_f16 = jyt_metal_make_pso(lib, "jyt_flash_attn_f16");
    jyt_tb.pso_matmul_qint8_f32 = jyt_metal_make_pso(lib, "jyt_matmul_qint8_f32");
    jyt_tb.pso_matmul_qint4_f32 = jyt_metal_make_pso(lib, "jyt_matmul_qint4_f32");
    jyt_tb.pso_dequant_qint8_f32 = jyt_metal_make_pso(lib, "jyt_dequant_qint8_f32");
    jyt_tb.pso_dequant_qint4_f32 = jyt_metal_make_pso(lib, "jyt_dequant_qint4_f32");
    jyt_tb.pso_bf16_to_f32 = jyt_metal_make_pso(lib, "jyt_bf16_to_f32");
    jyt_tb.pso_f32_to_bf16 = jyt_metal_make_pso(lib, "jyt_f32_to_bf16");
    jyt_tb.pso_gemm_f32 = jyt_metal_make_pso(lib, "jyt_gemm_f32");
    jyt_tb.pso_gemm_f16 = jyt_metal_make_pso(lib, "jyt_gemm_f16");
    jyt_objc_release(lib);
    if (jyt_tb.pso_binop_f32 && jyt_tb.pso_flash_attn_f32 && jyt_tb.pso_matmul_qint4_f32) {
      jyt_tb.metal_compute_available = 1;
    }
  }
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
}

static inline int jyt_metal_shaders_ensure(void) {
  jyt_tensor_backends_ensure();
  if (!jyt_tb.metal_available) return 0;
  pthread_once(&jyt_mtl_shaders_once, jyt_metal_shaders_init_impl);
  return jyt_tb.metal_compute_available;
}

static const char *jyt_mtl_finite_shader_src =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"kernel void jyt_check_finite_f32(\n"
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
"kernel void jyt_check_finite_f16(\n"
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

static void jyt_metal_finite_init_impl(void) {
  if (!jyt_tb.metal_available || !jyt_tb.cls_nsstring || !jyt_tb.sel_newLibraryWithSource) return;
  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  typedef void *(*ObjNoArgFn)(void *, void *);
  void *ns_src = ((StrFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_nsstring, jyt_tb.sel_stringWithUTF8String, jyt_mtl_finite_shader_src);
  void *err = NULL;
  void *lib = ns_src ? ((NewLibFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_device, jyt_tb.sel_newLibraryWithSource, ns_src, NULL, &err) : NULL;
  if (lib) {
    jyt_tb.pso_check_finite_f32 = jyt_metal_make_pso(lib, "jyt_check_finite_f32");
    jyt_tb.pso_check_finite_f16 = jyt_metal_make_pso(lib, "jyt_check_finite_f16");
    jyt_objc_release(lib);
  }
  void *fbuf = jyt_metal_new_shared_buffer(64u * 64u);
  void *fptr = fbuf ? ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(fbuf, jyt_tb.sel_contents) : NULL;
  if (jyt_tb.pso_check_finite_f32 && jyt_tb.pso_check_finite_f16 && fbuf && fptr) {
    memset(fptr, 0, 64u * 64u);
    jyt_tb.mtl_finite_flags_buf = fbuf;
    jyt_tb.mtl_finite_flags_ptr = fptr;
    for (int i = 0; i < 64; i++) atomic_init(&jyt_tb.mtl_finite_slots_busy[i], 0u);
    jyt_tb.metal_finite_available = 1;
  } else if (fbuf) {
    jyt_objc_release(fbuf);
  }
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
}

static inline int jyt_metal_finite_ensure(void) {
  jyt_tensor_backends_ensure();
  if (!jyt_tb.metal_available) return 0;
  pthread_once(&jyt_mtl_finite_once, jyt_metal_finite_init_impl);
  return jyt_tb.metal_finite_available;
}

static int jyt_metal_finite_claim_slot(void) {
  for (int i = 0; i < 64; i++) {
    if (atomic_exchange_explicit(&jyt_tb.mtl_finite_slots_busy[i], 1u, memory_order_acquire) == 0u) {
      return i;
    }
  }
  return -1;
}

static inline void jyt_metal_finite_release_slot(int slot) {
  if (slot >= 0 && slot < 64) {
    atomic_store_explicit(&jyt_tb.mtl_finite_slots_busy[slot], 0u, memory_order_release);
  }
}

static pthread_once_t jyt_mtl_reduce_once = PTHREAD_ONCE_INIT;

static const char *jyt_mtl_reduce_shader_src =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct ReduceRowParams { ulong rows; ulong cols; uint k; uint _pad; };\n"
"kernel void jyt_argmax_rows_f32(\n"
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
"kernel void jyt_argmax_rows_f16(\n"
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
"kernel void jyt_top_k_rows_f32(\n"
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
"kernel void jyt_top_k_rows_f16(\n"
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

static void jyt_metal_reduce_init_impl(void) {
  if (!jyt_tb.metal_available || !jyt_tb.cls_nsstring || !jyt_tb.sel_newLibraryWithSource) return;
  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  typedef void *(*StrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  void *ns_src = ((StrFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_nsstring, jyt_tb.sel_stringWithUTF8String, jyt_mtl_reduce_shader_src);
  void *err = NULL;
  void *lib = ns_src ? ((NewLibFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_device, jyt_tb.sel_newLibraryWithSource, ns_src, NULL, &err) : NULL;
  if (lib) {
    jyt_tb.pso_argmax_rows_f32 = jyt_metal_make_pso(lib, "jyt_argmax_rows_f32");
    jyt_tb.pso_argmax_rows_f16 = jyt_metal_make_pso(lib, "jyt_argmax_rows_f16");
    jyt_tb.pso_top_k_rows_f32 = jyt_metal_make_pso(lib, "jyt_top_k_rows_f32");
    jyt_tb.pso_top_k_rows_f16 = jyt_metal_make_pso(lib, "jyt_top_k_rows_f16");
    jyt_objc_release(lib);
    if (jyt_tb.pso_argmax_rows_f32 && jyt_tb.pso_argmax_rows_f16 &&
        jyt_tb.pso_top_k_rows_f32 && jyt_tb.pso_top_k_rows_f16) {
      jyt_tb.metal_reduce_available = 1;
    }
  }
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
}

static inline int jyt_metal_reduce_ensure(void) {
  jyt_tensor_backends_ensure();
  if (!jyt_tb.metal_available) return 0;
  pthread_once(&jyt_mtl_reduce_once, jyt_metal_reduce_init_impl);
  return jyt_tb.metal_reduce_available && jyt_metal_finite_ensure();
}

typedef struct JytMtlReleaseList {
  void **items;
  size_t count;
  size_t cap;
} JytMtlReleaseList;

static void jyt_mtl_release_list_push(JytMtlReleaseList *list, void *obj) {
  if (!list || !obj) return;
  if (list->count == list->cap) {
    size_t ncap = list->cap ? list->cap * 2u : 32u;
    list->items = (void **)jyt_xrealloc(list->items, ncap * sizeof(void *));
    list->cap = ncap;
  }
  list->items[list->count++] = obj;
}

static void jyt_mtl_release_list_drain(JytMtlReleaseList *list) {
  if (!list) return;
  for (size_t i = 0; i < list->count; i++) jyt_objc_release(list->items[i]);
  free(list->items);
  list->items = NULL;
  list->count = 0;
  list->cap = 0;
}

/* Obtain a Metal buffer view of a contiguous JytTensor (zero-copy when already Unified Memory). */
static void *jyt_metal_tensor_buffer(const JytTensor *t, JytMtlReleaseList *rlist, size_t *offset_bytes_out) {
  if (offset_bytes_out) *offset_bytes_out = 0;
  if (t->storage->is_metal_shared && t->storage->mtl_buffer) {
    if (offset_bytes_out && t->offset > 0) {
      *offset_bytes_out = t->offset * jyt_tensor_dtype_size(t->dtype);
    }
    return t->storage->mtl_buffer;
  }
  typedef void *(*ObjNoArgFn)(void *, void *);
  size_t blen = t->storage->byte_len > 0 ? t->storage->byte_len : 64u;
  void *buf = jyt_metal_new_shared_buffer(blen);
  if (!buf) return NULL;
  void *ptr = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(buf, jyt_tb.sel_contents);
  if (t->storage->byte_len > 0) memcpy(ptr, t->storage->data, t->storage->byte_len);
  if (offset_bytes_out && t->offset > 0) *offset_bytes_out = t->offset * jyt_tensor_dtype_size(t->dtype);
  jyt_mtl_release_list_push(rlist, buf);
  return buf;
}

static void *jyt_metal_qscales_buffer(const JytTensor *t, JytMtlReleaseList *rlist) {
  if (t->storage->q_scales_metal_shared && t->storage->q_scales_mtl_buffer) {
    return t->storage->q_scales_mtl_buffer;
  }
  typedef void *(*ObjNoArgFn)(void *, void *);
  size_t blen = t->storage->q_scales_byte_len > 0 ? t->storage->q_scales_byte_len : 64u;
  void *buf = jyt_metal_new_shared_buffer(blen);
  if (!buf) return NULL;
  void *ptr = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(buf, jyt_tb.sel_contents);
  if (t->storage->q_scales_byte_len > 0) memcpy(ptr, t->storage->q_scales, t->storage->q_scales_byte_len);
  jyt_mtl_release_list_push(rlist, buf);
  return buf;
}

static void jyt_metal_encode_1d_dispatch(void *cb, void *pso, size_t n_threads,
                                         void *const *bufs, const size_t *offsets, size_t n_bufs,
                                         const void *bytes, size_t bytes_len, size_t bytes_idx) {
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*SetPsoFn)(void *, void *, void *);
  typedef void (*SetBufFn)(void *, void *, void *, size_t, size_t);
  typedef void (*SetBytesFn)(void *, void *, const void *, size_t, size_t);
  typedef void (*DispatchFn)(void *, void *, JytMtlSize, JytMtlSize);
  typedef void (*VoidNoArgFn)(void *, void *);
  void *enc = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_computeCommandEncoder);
  ((SetPsoFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_setComputePipelineState, pso);
  for (size_t i = 0; i < n_bufs; i++) {
    ((SetBufFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_setBufferOffsetAtIndex, bufs[i], offsets ? offsets[i] : 0u, i);
  }
  if (bytes && bytes_len > 0) {
    ((SetBytesFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_setBytesLengthAtIndex, bytes, bytes_len, bytes_idx);
  }
  size_t max_grid = ((size_t)UINT32_MAX) & ~(size_t)255u;
  size_t dispatch_n = n_threads > max_grid ? max_grid : n_threads;
  size_t tg = dispatch_n < 256u ? dispatch_n : 256u;
  if (tg == 0u) tg = 1u;
  JytMtlSize grid = { dispatch_n, 1u, 1u };
  JytMtlSize tgsz = { tg, 1u, 1u };
  ((DispatchFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_dispatchThreads, grid, tgsz);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_endEncoding);
}

static void jyt_metal_encode_tg_dispatch(void *cb, void *pso, JytMtlSize grid_tg, JytMtlSize tg_size,
                                         void *const *bufs, const size_t *offsets, size_t n_bufs,
                                         const void *bytes, size_t bytes_len, size_t bytes_idx) {
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*SetPsoFn)(void *, void *, void *);
  typedef void (*SetBufFn)(void *, void *, void *, size_t, size_t);
  typedef void (*SetBytesFn)(void *, void *, const void *, size_t, size_t);
  typedef void (*DispatchFn)(void *, void *, JytMtlSize, JytMtlSize);
  typedef void (*VoidNoArgFn)(void *, void *);
  void *enc = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_computeCommandEncoder);
  ((SetPsoFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_setComputePipelineState, pso);
  for (size_t i = 0; i < n_bufs; i++) {
    ((SetBufFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_setBufferOffsetAtIndex, bufs[i], offsets ? offsets[i] : 0u, i);
  }
  if (bytes && bytes_len > 0) {
    ((SetBytesFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_setBytesLengthAtIndex, bytes, bytes_len, bytes_idx);
  }
  ((DispatchFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_dispatchThreadgroups, grid_tg, tg_size);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_tb.sel_endEncoding);
}

/* Apple Metal 4 + MPS Unified Memory Batched/2D Float32 & Float16 GEMM.
 * Supports pipelining (repeats > 1 in 1 command buffer) and encoding into an existing_cb! */
static int jyt_metal_mps_gemm_ex(uint8_t dtype, size_t batch, size_t M, size_t N, size_t K,
                                 int transA, int transB, double alpha,
                                 const void *A_ptr, void *A_mtl,
                                 const void *B_ptr, void *B_mtl,
                                 void *C_ptr, void *C_mtl,
                                 size_t repeats, void *existing_cb, JytMtlReleaseList *ext_rlist,
                                 int *gpu_finite_status_out) {
  if (!jyt_tb.metal_available || batch == 0 || M == 0 || N == 0 || K == 0) return 0;
  if (dtype != JYT_TENSOR_F32 && dtype != JYT_TENSOR_F16) return 0;
  if (repeats == 0) repeats = 1;

  uint32_t mps_dtype = (dtype == JYT_TENSOR_F16) ? JYT_MPS_DATA_TYPE_FLOAT16 : JYT_MPS_DATA_TYPE_FLOAT32;
  size_t esize = (dtype == JYT_TENSOR_F16) ? sizeof(uint16_t) : sizeof(float);

  typedef size_t (*RowBytesFn)(void *, void *, size_t, uint32_t);
  typedef void *(*Desc2DFn)(void *, void *, size_t, size_t, size_t, uint32_t);
  typedef void *(*Desc3DFn)(void *, void *, size_t, size_t, size_t, size_t, size_t, uint32_t);
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*VoidNoArgFn)(void *, void *);
  typedef void *(*InitMatFn)(void *, void *, void *, void *);
  typedef void *(*InitMatmulFn)(void *, void *, void *, JytObjcBool, JytObjcBool, size_t, size_t, size_t, double, double);
  typedef void (*SetBatchFn)(void *, void *, size_t);
  typedef void (*EncodeMatmulFn)(void *, void *, void *, void *, void *, void *);

  void *pool = existing_cb ? NULL : (jyt_tb.pool_push ? jyt_tb.pool_push() : NULL);
  int ok = 0;

  size_t a_rows = transA ? K : M;
  size_t a_cols = transA ? M : K;
  size_t b_rows = transB ? N : K;
  size_t b_cols = transB ? K : N;

  size_t a_rb = ((RowBytesFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_rowBytesForColumnsDataType, a_cols, mps_dtype);
  size_t b_rb = ((RowBytesFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_rowBytesForColumnsDataType, b_cols, mps_dtype);
  size_t c_rb = ((RowBytesFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_rowBytesForColumnsDataType, N, mps_dtype);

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
  double t_stage0 = existing_cb ? 0.0 : jyt_tensor_now_us();

  if (!a_zero_copy) {
    if (existing_cb && !A_ptr) return 0;
    if (a_mat_bytes > 0u && batch > SIZE_MAX / a_mat_bytes) goto cleanup;
    bufA = jyt_metal_new_shared_buffer(batch * a_mat_bytes);
    if (!bufA) goto cleanup;
    char *dst = (char *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufA, jyt_tb.sel_contents);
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
    bufB = jyt_metal_new_shared_buffer(batch * b_mat_bytes);
    if (!bufB) goto cleanup;
    char *dst = (char *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufB, jyt_tb.sel_contents);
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
    bufC = jyt_metal_new_shared_buffer(batch * c_mat_bytes);
    if (!bufC) goto cleanup;
  }
  double t_setup0 = existing_cb ? 0.0 : jyt_tensor_now_us();
  if (!existing_cb && (!a_zero_copy || !b_zero_copy || !c_zero_copy)) {
    conv_us += (t_setup0 - t_stage0);
  }

  void *descA = (batch == 1)
    ? ((Desc2DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor2D, a_rows, a_cols, a_rb, mps_dtype)
    : ((Desc3DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor3D, a_rows, a_cols, batch, a_rb, a_mat_bytes, mps_dtype);
  void *descB = (batch == 1)
    ? ((Desc2DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor2D, b_rows, b_cols, b_rb, mps_dtype)
    : ((Desc3DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor3D, b_rows, b_cols, batch, b_rb, b_mat_bytes, mps_dtype);
  void *descC = (batch == 1)
    ? ((Desc2DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor2D, M, N, c_rb, mps_dtype)
    : ((Desc3DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor3D, M, N, batch, c_rb, c_mat_bytes, mps_dtype);

  void *matA = ((InitMatFn)jyt_tb.objc_msgSend_ptr)(((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_matrix, jyt_tb.sel_alloc), jyt_tb.sel_initWithBufferDescriptor, bufA, descA);
  void *matB = ((InitMatFn)jyt_tb.objc_msgSend_ptr)(((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_matrix, jyt_tb.sel_alloc), jyt_tb.sel_initWithBufferDescriptor, bufB, descB);
  void *matC = ((InitMatFn)jyt_tb.objc_msgSend_ptr)(((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_matrix, jyt_tb.sel_alloc), jyt_tb.sel_initWithBufferDescriptor, bufC, descC);

  void *mm = ((InitMatmulFn)jyt_tb.objc_msgSend_ptr)(
      ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_matmul, jyt_tb.sel_alloc),
      jyt_tb.sel_initMatmul, jyt_tb.mtl_device,
      (JytObjcBool)(transA ? 1 : 0), (JytObjcBool)(transB ? 1 : 0),
      M, N, K, alpha, 0.0);
  if (batch > 1) {
    ((SetBatchFn)jyt_tb.objc_msgSend_ptr)(mm, jyt_tb.sel_setBatchSize, batch);
  }

  void *cb = existing_cb ? existing_cb : ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
  for (size_t rep = 0; rep < repeats; rep++) {
    ((EncodeMatmulFn)jyt_tb.objc_msgSend_ptr)(mm, jyt_tb.sel_encodeMatmul, cb, matA, matB, matC);
  }

  int finite_slot = -1;
  if (!existing_cb && gpu_finite_status_out && c_zero_copy && (batch * M * N) >= 16384u && jyt_metal_finite_ensure()) {
    finite_slot = jyt_metal_finite_claim_slot();
    if (finite_slot >= 0) {
      uint32_t *slot_ptr = (uint32_t *)((char *)jyt_tb.mtl_finite_flags_ptr + (size_t)finite_slot * 64u);
      *slot_ptr = 0u;
      uint64_t total_elems = (uint64_t)(batch * M * N);
      size_t n4 = (size_t)((total_elems + 3u) >> 2u);
      size_t dispatch_n = ((n4 + 255u) / 256u) * 256u;
      if (dispatch_n < 256u) dispatch_n = 256u;
      if (dispatch_n > 65536u) dispatch_n = 65536u;
      void *fbufs[2] = { bufC, jyt_tb.mtl_finite_flags_buf };
      size_t foffs[2] = { 0u, (size_t)finite_slot * 64u };
      void *fpso = (dtype == JYT_TENSOR_F16) ? jyt_tb.pso_check_finite_f16 : jyt_tb.pso_check_finite_f32;
      jyt_metal_encode_1d_dispatch(cb, fpso, dispatch_n, fbufs, foffs, 2u, &total_elems, sizeof(total_elems), 2u);
    }
  }

  if (existing_cb) {
    if (ext_rlist) {
      jyt_mtl_release_list_push(ext_rlist, mm);
      jyt_mtl_release_list_push(ext_rlist, matC);
      jyt_mtl_release_list_push(ext_rlist, matB);
      jyt_mtl_release_list_push(ext_rlist, matA);
      if (!a_zero_copy && bufA) jyt_mtl_release_list_push(ext_rlist, bufA);
      if (!b_zero_copy && bufB) jyt_mtl_release_list_push(ext_rlist, bufB);
    } else {
      jyt_objc_release(mm);
      jyt_objc_release(matC);
      jyt_objc_release(matB);
      jyt_objc_release(matA);
      if (!a_zero_copy && bufA) jyt_objc_release(bufA);
      if (!b_zero_copy && bufB) jyt_objc_release(bufB);
    }
    return 1;
  }

  double t_sync0 = jyt_tensor_now_us();
  setup_us = t_sync0 - t_setup0;
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_commit);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_waitUntilCompleted);
  double t_sync1 = jyt_tensor_now_us();
  sync_us = t_sync1 - t_sync0;

  void *err = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_error);
  if (!err) {
    if (!c_zero_copy) {
      double t_rb0 = jyt_tensor_now_us();
      const char *src = (const char *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufC, jyt_tb.sel_contents);
      for (size_t b = 0; b < batch; b++) {
        const char *src_m = src + b * c_mat_bytes;
        char *dst_m = (char *)C_ptr + b * M * c_tight_rb;
        if (c_rb == c_tight_rb) {
          memcpy(dst_m, src_m, c_mat_bytes);
        } else {
          for (size_t r = 0; r < M; r++) memcpy(dst_m + r * c_tight_rb, src_m + r * c_rb, c_tight_rb);
        }
      }
      conv_us += (jyt_tensor_now_us() - t_rb0);
    }
    jyt_tensor_last_setup_us += setup_us;
    jyt_tensor_last_convert_us += conv_us;
    jyt_tensor_last_sync_us += sync_us;
    if (finite_slot >= 0 && gpu_finite_status_out) {
      const volatile uint32_t *slot_ptr = (const volatile uint32_t *)((const char *)jyt_tb.mtl_finite_flags_ptr + (size_t)finite_slot * 64u);
      *gpu_finite_status_out = (*slot_ptr == 0u) ? 1 : -1;
    }
    atomic_store_explicit(&jyt_tb.metal_mps_warm, 1, memory_order_release);
    ok = 1;
  }
  jyt_metal_finite_release_slot(finite_slot);

  jyt_objc_release(mm);
  jyt_objc_release(matC);
  jyt_objc_release(matB);
  jyt_objc_release(matA);

cleanup:
  if (!c_zero_copy && bufC) jyt_objc_release(bufC);
  if (!b_zero_copy && bufB) jyt_objc_release(bufB);
  if (!a_zero_copy && bufA) jyt_objc_release(bufA);
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
  return ok;
}

/* Single-command-buffer GPU BF16 GEMM: bf16_to_f32(A,B) -> MPS f32 GEMM -> f32_to_bf16(C). */
static int jyt_metal_bf16_gemm(size_t batch, size_t M, size_t N, size_t K,
                               int transA, int transB, double alpha,
                               const JytTensor *ua, const JytTensor *ub, JytTensor *out,
                               size_t repeats) {
  if (!jyt_metal_shaders_ensure() || !jyt_tb.pso_bf16_to_f32 || !jyt_tb.pso_f32_to_bf16) return 0;
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*VoidNoArgFn)(void *, void *);

  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  JytMtlReleaseList rlist = {NULL, 0, 0};
  int ok = 0;

  size_t na = batch * M * K;
  size_t nb = batch * K * N;
  size_t nc = batch * M * N;
  size_t offA = 0, offB = 0, offC = 0;
  double t_bf_setup0 = jyt_tensor_now_us();
  void *bufA_bf = jyt_metal_tensor_buffer(ua, &rlist, &offA);
  void *bufB_bf = jyt_metal_tensor_buffer(ub, &rlist, &offB);
  void *bufC_bf = jyt_metal_tensor_buffer(out, &rlist, &offC);
  void *bufA_f32 = (na <= SIZE_MAX / sizeof(float)) ? jyt_metal_new_shared_buffer(na * sizeof(float)) : NULL;
  void *bufB_f32 = (nb <= SIZE_MAX / sizeof(float)) ? jyt_metal_new_shared_buffer(nb * sizeof(float)) : NULL;
  void *bufC_f32 = (nc <= SIZE_MAX / sizeof(float)) ? jyt_metal_new_shared_buffer(nc * sizeof(float)) : NULL;
  if (!bufA_bf || !bufB_bf || !bufC_bf || !bufA_f32 || !bufB_f32 || !bufC_f32) goto done;
  jyt_mtl_release_list_push(&rlist, bufA_f32);
  jyt_mtl_release_list_push(&rlist, bufB_f32);
  jyt_mtl_release_list_push(&rlist, bufC_f32);

  void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
  uint64_t ua_n = (uint64_t)na, ub_n = (uint64_t)nb, uc_n = (uint64_t)nc;
  void *ba_pair[2] = { bufA_bf, bufA_f32 };
  size_t oa_pair[2] = { offA, 0u };
  jyt_metal_encode_1d_dispatch(cb, jyt_tb.pso_bf16_to_f32, na, ba_pair, oa_pair, 2u, &ua_n, sizeof(ua_n), 2u);
  void *bb_pair[2] = { bufB_bf, bufB_f32 };
  size_t ob_pair[2] = { offB, 0u };
  jyt_metal_encode_1d_dispatch(cb, jyt_tb.pso_bf16_to_f32, nb, bb_pair, ob_pair, 2u, &ub_n, sizeof(ub_n), 2u);

  if (!jyt_metal_mps_gemm_ex(JYT_TENSOR_F32, batch, M, N, K, transA, transB, alpha,
                             NULL, bufA_f32, NULL, bufB_f32, NULL, bufC_f32,
                             repeats, cb, &rlist, NULL)) {
    /* Non-MPS-aligned rowBytes: run tiled Metal 4 compute GEMM inside the same command buffer! */
    if (transA || transB || !jyt_tb.pso_gemm_f32) goto done;
    typedef struct { uint32_t B; uint32_t M; uint32_t N; uint32_t K; } JytMtlGemmParams;
    JytMtlGemmParams gp = { (uint32_t)batch, (uint32_t)M, (uint32_t)N, (uint32_t)K };
    void *gbufs[3] = { bufA_f32, bufB_f32, bufC_f32 };
    JytMtlSize gtg = { (N + 15u) / 16u, (M + 15u) / 16u, batch };
    JytMtlSize tgs = { 16u, 16u, 1u };
    for (size_t rep = 0; rep < repeats; rep++) {
      jyt_metal_encode_tg_dispatch(cb, jyt_tb.pso_gemm_f32, gtg, tgs, gbufs, NULL, 3u, &gp, sizeof(gp), 3u);
    }
  }

  void *bc_pair[2] = { bufC_f32, bufC_bf };
  size_t oc_pair[2] = { 0u, offC };
  jyt_metal_encode_1d_dispatch(cb, jyt_tb.pso_f32_to_bf16, nc, bc_pair, oc_pair, 2u, &uc_n, sizeof(uc_n), 2u);

  double t_bf_sync0 = jyt_tensor_now_us();
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_commit);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_waitUntilCompleted);
  double t_bf_sync1 = jyt_tensor_now_us();
  if (!((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_error)) {
    double rb_us = 0.0;
    if (!out->storage->is_metal_shared) {
      double t_rb0 = jyt_tensor_now_us();
      const void *src = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufC_bf, jyt_tb.sel_contents);
      memcpy(out->storage->data, src, out->storage->byte_len);
      rb_us = jyt_tensor_now_us() - t_rb0;
    }
    jyt_tensor_last_setup_us += (t_bf_sync0 - t_bf_setup0);
    jyt_tensor_last_convert_us += rb_us;
    jyt_tensor_last_sync_us += (t_bf_sync1 - t_bf_sync0);
    ok = 1;
  }

done:
  jyt_mtl_release_list_drain(&rlist);
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
  return ok;
}

static int jyt_metal_mps_softmax_f32(size_t rows, size_t cols, const float *in_ptr, void *in_mtl, float *out_ptr, void *out_mtl) {
  if (!jyt_tb.metal_available || !jyt_tb.cls_mps_softmax || rows == 0 || cols == 0) return 0;

  typedef size_t (*RowBytesFn)(void *, void *, size_t, uint32_t);
  typedef void *(*Desc2DFn)(void *, void *, size_t, size_t, size_t, uint32_t);
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef void (*VoidNoArgFn)(void *, void *);
  typedef void *(*InitMatFn)(void *, void *, void *, void *);
  typedef void *(*InitDevFn)(void *, void *, void *);
  typedef void (*EncodeSmFn)(void *, void *, void *, void *, void *);

  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  int ok = 0;

  size_t rb = ((RowBytesFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_rowBytesForColumnsDataType, cols, JYT_MPS_DATA_TYPE_FLOAT32);
  size_t tight_rb = cols * sizeof(float);
  int in_zc = (in_mtl != NULL && rb == tight_rb);
  int out_zc = (out_mtl != NULL && rb == tight_rb);
  if (rb > 0u && rows > SIZE_MAX / rb) goto cleanup;
  size_t bytes = rows * rb;

  void *bufIn = in_zc ? in_mtl : NULL;
  void *bufOut = out_zc ? out_mtl : NULL;
  if (!in_zc) {
    bufIn = jyt_metal_new_shared_buffer(bytes);
    if (!bufIn) goto cleanup;
    char *dst = (char *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufIn, jyt_tb.sel_contents);
    if (rb == tight_rb) {
      memcpy(dst, in_ptr, bytes);
    } else {
      for (size_t r = 0; r < rows; r++) memcpy(dst + r * rb, (const char *)in_ptr + r * tight_rb, tight_rb);
    }
  }
  if (!out_zc) {
    bufOut = jyt_metal_new_shared_buffer(bytes);
    if (!bufOut) goto cleanup;
  }

  void *desc = ((Desc2DFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_desc, jyt_tb.sel_matrixDescriptor2D, rows, cols, rb, JYT_MPS_DATA_TYPE_FLOAT32);
  void *matIn = ((InitMatFn)jyt_tb.objc_msgSend_ptr)(((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_matrix, jyt_tb.sel_alloc), jyt_tb.sel_initWithBufferDescriptor, bufIn, desc);
  void *matOut = ((InitMatFn)jyt_tb.objc_msgSend_ptr)(((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_matrix, jyt_tb.sel_alloc), jyt_tb.sel_initWithBufferDescriptor, bufOut, desc);
  void *sm = ((InitDevFn)jyt_tb.objc_msgSend_ptr)(((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.cls_mps_softmax, jyt_tb.sel_alloc), jyt_tb.sel_initWithDevice, jyt_tb.mtl_device);

  void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
  ((EncodeSmFn)jyt_tb.objc_msgSend_ptr)(sm, jyt_tb.sel_encodeSoftmax, cb, matIn, matOut);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_commit);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_waitUntilCompleted);

  if (!((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_error)) {
    if (!out_zc) {
      const char *src = (const char *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(bufOut, jyt_tb.sel_contents);
      if (rb == tight_rb) {
        memcpy(out_ptr, src, bytes);
      } else {
        for (size_t r = 0; r < rows; r++) memcpy((char *)out_ptr + r * tight_rb, src + r * rb, tight_rb);
      }
    }
    ok = 1;
  }

  jyt_objc_release(sm);
  jyt_objc_release(matOut);
  jyt_objc_release(matIn);

cleanup:
  if (!out_zc && bufOut) jyt_objc_release(bufOut);
  if (!in_zc && bufIn) jyt_objc_release(bufIn);
  if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
  return ok;
}
#endif /* __APPLE__ */

#if defined(__linux__)
static int jyt_cuda_cublas_gemm_f32(size_t M, size_t N, size_t K, float alpha,
                                    const float *A, const float *B, float *C) {
  if (!jyt_tb.cuda_available || !jyt_tb.cublas_handle) return 0;
  void *dA = NULL, *dB = NULL, *dC = NULL;
  size_t sA = M * K * sizeof(float), sB = K * N * sizeof(float), sC = M * N * sizeof(float);
  double t0 = jyt_tensor_now_us();
  if (jyt_tb.cuda_malloc(&dA, sA) != 0) return 0;
  if (jyt_tb.cuda_malloc(&dB, sB) != 0) { jyt_tb.cuda_free(dA); return 0; }
  if (jyt_tb.cuda_malloc(&dC, sC) != 0) { jyt_tb.cuda_free(dB); jyt_tb.cuda_free(dA); return 0; }
  double t1 = jyt_tensor_now_us();
  jyt_tensor_last_setup_us += (t1 - t0);
  int ok = 0;
  float beta = 0.0f;
  if (jyt_tb.cuda_memcpy(dA, A, sA, 1) == 0 && jyt_tb.cuda_memcpy(dB, B, sB, 1) == 0) {
    double t2 = jyt_tensor_now_us();
    jyt_tensor_last_convert_us += (t2 - t1);
    /* Row-major C = A*B equals col-major C^T = B^T * A^T. */
    pthread_mutex_lock(&jyt_tb.cublas_mutex);
    int st = jyt_tb.cublas_sgemm(jyt_tb.cublas_handle, 0, 0, (int)N, (int)M, (int)K,
                                 &alpha, (const float *)dB, (int)N,
                                 (const float *)dA, (int)K,
                                 &beta, (float *)dC, (int)N);
    if (st == 0 && jyt_tb.cuda_sync) (void)jyt_tb.cuda_sync();
    pthread_mutex_unlock(&jyt_tb.cublas_mutex);
    double t3 = jyt_tensor_now_us();
    jyt_tensor_last_sync_us += (t3 - t2);
    if (st == 0 && jyt_tb.cuda_memcpy(C, dC, sC, 2) == 0) {
      jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t3);
      atomic_store_explicit(&jyt_tb.cuda_warm, 1, memory_order_release);
      ok = 1;
    }
  }
  jyt_tb.cuda_free(dC);
  jyt_tb.cuda_free(dB);
  jyt_tb.cuda_free(dA);
  return ok;
}

static int jyt_cuda_cublas_gemm_f64(size_t M, size_t N, size_t K, double alpha,
                                    const double *A, const double *B, double *C) {
  if (!jyt_tb.cuda_available || !jyt_tb.cublas_handle) return 0;
  void *dA = NULL, *dB = NULL, *dC = NULL;
  size_t sA = M * K * sizeof(double), sB = K * N * sizeof(double), sC = M * N * sizeof(double);
  double t0 = jyt_tensor_now_us();
  if (jyt_tb.cuda_malloc(&dA, sA) != 0) return 0;
  if (jyt_tb.cuda_malloc(&dB, sB) != 0) { jyt_tb.cuda_free(dA); return 0; }
  if (jyt_tb.cuda_malloc(&dC, sC) != 0) { jyt_tb.cuda_free(dB); jyt_tb.cuda_free(dA); return 0; }
  double t1 = jyt_tensor_now_us();
  jyt_tensor_last_setup_us += (t1 - t0);
  int ok = 0;
  double beta = 0.0;
  if (jyt_tb.cuda_memcpy(dA, A, sA, 1) == 0 && jyt_tb.cuda_memcpy(dB, B, sB, 1) == 0) {
    double t2 = jyt_tensor_now_us();
    jyt_tensor_last_convert_us += (t2 - t1);
    pthread_mutex_lock(&jyt_tb.cublas_mutex);
    int st = jyt_tb.cublas_dgemm(jyt_tb.cublas_handle, 0, 0, (int)N, (int)M, (int)K,
                                 &alpha, (const double *)dB, (int)N,
                                 (const double *)dA, (int)K,
                                 &beta, (double *)dC, (int)N);
    if (st == 0 && jyt_tb.cuda_sync) (void)jyt_tb.cuda_sync();
    pthread_mutex_unlock(&jyt_tb.cublas_mutex);
    double t3 = jyt_tensor_now_us();
    jyt_tensor_last_sync_us += (t3 - t2);
    if (st == 0 && jyt_tb.cuda_memcpy(C, dC, sC, 2) == 0) {
      jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t3);
      atomic_store_explicit(&jyt_tb.cuda_warm, 1, memory_order_release);
      ok = 1;
    }
  }
  jyt_tb.cuda_free(dC);
  jyt_tb.cuda_free(dB);
  jyt_tb.cuda_free(dA);
  return ok;
}
#endif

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

/* Backend-aware, dtype-aware, shape-aware, residency-aware, warmth-aware auto policy for matmul.
 * Returns 1 to run on GPU, 0 to run on CPU, and populates *reason_out with an inspectable policy reason. */
static int jyt_tensor_matmul_decide_auto(uint8_t dtype, size_t batch, size_t M, size_t N, size_t K,
                                         size_t repeats, int a_resident_gpu, int b_resident_gpu,
                                         const char **reason_out) {
  if (!jyt_tensor_gpu_available()) {
    *reason_out = "no_gpu_available";
    return 0;
  }
  int gpu_dtype = (dtype == JYT_TENSOR_F32 || dtype == JYT_TENSOR_F16 || dtype == JYT_TENSOR_BF16 ||
                   (jyt_tb.cuda_available && dtype == JYT_TENSOR_F64));
  if (!gpu_dtype) {
    if (dtype == JYT_TENSOR_F64 && jyt_tb.metal_available) {
      *reason_out = "unsupported_dtype_f64_on_metal";
    } else {
      *reason_out = "unsupported_dtype_on_gpu";
    }
    return 0;
  }

  size_t es = jyt_tensor_dtype_size(dtype);
  double dm = (double)M, dn = (double)N, dk = (double)K, db = (double)batch, dr = (double)repeats;
  double flops = 2.0 * db * dm * dn * dk * dr;
  double a_bytes = db * dm * dk * (double)es;
  double b_bytes = db * dk * dn * (double)es;
  double c_bytes = db * dm * dn * (double)es;
  double io_bytes = a_bytes + b_bytes + c_bytes;
  double intensity = (io_bytes > 0.0) ? (flops / io_bytes) : 0.0;

  /* Estimate CPU cost (us) using available BLAS/AMX backend and dtype conversion work. */
  double cpu_us = 0.0;
  if (jyt_tb.accelerate_available) {
    if (dtype == JYT_TENSOR_F16 || dtype == JYT_TENSOR_BF16) {
      cpu_us = 15.0 + (io_bytes / 1.5e3) + (flops / 3.8e6);
    } else if (dtype == JYT_TENSOR_F64) {
      cpu_us = 15.0 + (flops / 1.9e6) + (io_bytes / 1.5e5);
    } else {
      cpu_us = 15.0 + (flops / 3.8e6) + (io_bytes / 1.5e5);
    }
  } else if (jyt_tb.openblas_available) {
    if (dtype == JYT_TENSOR_F16 || dtype == JYT_TENSOR_BF16) {
      cpu_us = 25.0 + (io_bytes / 1.5e3) + (flops / 3.5e5);
    } else if (dtype == JYT_TENSOR_F64) {
      cpu_us = 25.0 + (flops / 1.8e5) + (io_bytes / 4.0e4);
    } else {
      cpu_us = 25.0 + (flops / 3.5e5) + (io_bytes / 4.0e4);
    }
  } else {
    cpu_us = 25.0 + (flops / 3.0e4) + (io_bytes / 2.0e4);
  }

#if defined(__APPLE__)
  if (jyt_tb.metal_available) {
    double max_buf = a_bytes > b_bytes ? a_bytes : b_bytes;
    if (c_bytes > max_buf) max_buf = c_bytes;
    if (jyt_tb.mtl_max_buffer_length > 0u && max_buf > (double)jyt_tb.mtl_max_buffer_length) {
      *reason_out = "exceeds_gpu_buffer_limit";
      return 0;
    }
    if (jyt_tb.gpu_memory_bytes > 0u && io_bytes > (double)jyt_tb.gpu_memory_bytes * 0.75) {
      *reason_out = "exceeds_gpu_buffer_limit";
      return 0;
    }

    if (dtype == JYT_TENSOR_F32 && (M == 1u || N == 1u || K == 1u || intensity < 16.0)) {
      *reason_out = "auto_cpu_low_intensity";
      return 0;
    }

    double stage_bytes = (a_resident_gpu ? 0.0 : a_bytes) + (b_resident_gpu ? 0.0 : b_bytes);
    double stage_us = stage_bytes / 3.0e4;
    double dispatch_us = 380.0;
    double gpu_compute_us = 0.0;
    if (dtype == JYT_TENSOR_F16) {
      gpu_compute_us = (flops / 2.8e7) + (io_bytes / 2.5e5);
    } else if (dtype == JYT_TENSOR_BF16) {
      gpu_compute_us = 150.0 + (flops / 1.2e7) + (io_bytes / 1.0e5);
    } else {
      gpu_compute_us = (flops / 1.4e7) + (io_bytes / 2.5e5);
    }
    double warm_gpu_us = dispatch_us + stage_us + gpu_compute_us;
    double resident_gpu_us = dispatch_us + gpu_compute_us;
    int both_resident = (a_resident_gpu && b_resident_gpu);
    double margin = both_resident ? 1.25 : 1.50;

    if (cpu_us <= warm_gpu_us * margin) {
      if (!both_resident && cpu_us > resident_gpu_us * 1.25) {
        *reason_out = "auto_cpu_host_transfer";
      } else {
        *reason_out = "auto_cpu_small_work";
      }
      return 0;
    }

    int is_warm = atomic_load_explicit(&jyt_tb.metal_mps_warm, memory_order_acquire);
    if (!is_warm && repeats == 1u) {
      double cold_penalty_us = 10000.0;
      if (cpu_us <= (warm_gpu_us + cold_penalty_us) * 1.10) {
        size_t prev_heavy = atomic_fetch_add_explicit(&jyt_tb.metal_auto_heavy_calls, 1u, memory_order_acq_rel);
        if (prev_heavy == 0u) {
          *reason_out = "auto_cpu_cold_gpu";
          return 0;
        }
      }
    }

    if (dtype == JYT_TENSOR_F16 || dtype == JYT_TENSOR_BF16) {
      *reason_out = "auto_metal_f16_threshold";
    } else if (both_resident) {
      *reason_out = "auto_metal_device_resident";
    } else {
      *reason_out = "auto_metal_dense_threshold";
    }
    return 1;
  }
#endif

#if defined(__linux__)
  if (jyt_tb.cuda_available) {
    if (dtype == JYT_TENSOR_F32 && (M == 1u || N == 1u || K == 1u || intensity < 16.0)) {
      *reason_out = "auto_cpu_low_intensity";
      return 0;
    }
    double pcie_us = io_bytes / 1.2e4;
    double dispatch_us = 350.0;
    double gpu_compute_us = (dtype == JYT_TENSOR_F64)
      ? (flops / 1.5e6)
      : (flops / 1.0e7);
    double gpu_us = dispatch_us + pcie_us + gpu_compute_us;
    if (cpu_us <= gpu_us * 1.40) {
      *reason_out = (pcie_us > gpu_compute_us) ? "auto_cpu_host_transfer" : "auto_cpu_small_work";
      return 0;
    }
    *reason_out = "auto_cuda_dense_threshold";
    return 1;
  }
#endif

  (void)a_resident_gpu;
  (void)b_resident_gpu;
  (void)intensity;
  (void)cpu_us;
  *reason_out = "no_gpu_available";
  return 0;
}

static JytTensor *jyt_tensor_matmul_core_ex_dev(const JytTensor *a, const JytTensor *b, double alpha,
                                                size_t repeats, uint8_t force_dev_override) {
  jyt_tensor_backends_ensure();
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

  uint8_t dev = a->device_pref;
  if (b->device_pref == JYT_TENSOR_DEV_GPU) dev = JYT_TENSOR_DEV_GPU;
  else if (dev == JYT_TENSOR_DEV_AUTO && b->device_pref != JYT_TENSOR_DEV_AUTO) dev = b->device_pref;
  if (force_dev_override != JYT_TENSOR_DEV_AUTO) dev = force_dev_override;

  int env_forced = 0;
  if (!jyt_tensor_apply_env_device_override(&dev, &env_forced)) return NULL;

  jyt_tensor_last_dtype = jyt_tensor_dtype_name(a->dtype);
  jyt_tensor_last_device_req = jyt_tensor_device_name(dev);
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
    JytTensor *out = jyt_tensor_alloc_new_with_storage(a->ndim, out_shape, a->dtype, dev, JYT_TENSOR_DEV_CPU, 1);
    if (!out) return NULL;
    jyt_tensor_last_backend = "empty";
    jyt_tensor_last_fallback_reason = "empty_input";
    jyt_tensor_last_policy_reason = "empty_input";
    return out;
  }

  /* Detect zero-copy transposed 2D views so BLAS/MPS consume them without copying! */
  int transA = (a->ndim == 2 && !a->is_contiguous && jyt_tensor_is_2d_transposed_contiguous(a));
  int transB = (b->ndim == 2 && !b->is_contiguous && jyt_tensor_is_2d_transposed_contiguous(b));
  int a_resident_gpu = ((a->is_contiguous || transA) && a->offset == 0 && a->storage->is_metal_shared);
  int b_resident_gpu = ((b->is_contiguous || transB) && b->offset == 0 && b->storage->is_metal_shared);

  /* Decide CPU vs GPU BEFORE allocating output buffer so CPU-routed auto ops avoid MTLBuffer overhead. */
  const char *policy_reason = "";
  int want_gpu = 0;
  if (a->dtype == JYT_TENSOR_I64) {
    if (dev == JYT_TENSOR_DEV_CPU) policy_reason = env_forced ? "env_forced_cpu" : "forced_cpu";
    else if (dev == JYT_TENSOR_DEV_SCALAR) policy_reason = env_forced ? "env_forced_scalar" : "forced_scalar";
    else if (jyt_tb.metal_available) policy_reason = "unsupported_dtype_i64_on_metal";
    else if (jyt_tb.cuda_available) policy_reason = "unsupported_dtype_i64_on_cuda";
    else policy_reason = "unsupported_dtype_i64";
  } else if (dev == JYT_TENSOR_DEV_SCALAR) {
    policy_reason = env_forced ? "env_forced_scalar" : "forced_scalar";
  } else if (dev == JYT_TENSOR_DEV_CPU) {
    policy_reason = env_forced ? "env_forced_cpu" : "forced_cpu";
  } else if (dev == JYT_TENSOR_DEV_GPU) {
    want_gpu = 1;
    policy_reason = env_forced ? "env_forced_gpu" : "forced_gpu";
  } else {
    want_gpu = jyt_tensor_matmul_decide_auto(a->dtype, batch, M, N, K, repeats,
                                             a_resident_gpu, b_resident_gpu, &policy_reason);
  }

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
          atomic_store_explicit(&jyt_tb.metal_mps_warm, 1, memory_order_release);
          jyt_tensor_last_backend = repeats > 1 ? "metal_mps_bf16_pipelined" : "metal_mps_bf16";
          jyt_tensor_last_fallback_reason = "";
          jyt_tensor_last_policy_reason = policy_reason;
        }
      } else if (dev == JYT_TENSOR_DEV_GPU) {
        /* Explicit Device.gpu() on f64: stage to Metal MPS f32 so GPU never silently runs on CPU. */
        double t_st0 = jyt_tensor_now_us();
        JytTensor *af = jyt_tensor_make_contiguous_copy(ua, JYT_TENSOR_F32, JYT_TENSOR_DEV_GPU);
        JytTensor *bf = jyt_tensor_make_contiguous_copy(ub, JYT_TENSOR_F32, JYT_TENSOR_DEV_GPU);
        JytTensor *cf = (af && bf) ? jyt_tensor_alloc_new(a->ndim, out_shape, JYT_TENSOR_F32, JYT_TENSOR_DEV_GPU, 0) : NULL;
        jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t_st0);
        if (af && bf && cf) {
          ran_gpu = jyt_metal_mps_gemm_ex(JYT_TENSOR_F32, batch, M, N, K, 0, 0, alpha,
                                          af->storage->data, af->storage->mtl_buffer,
                                          bf->storage->data, bf->storage->mtl_buffer,
                                          cf->storage->data, cf->storage->mtl_buffer, repeats, NULL, NULL, NULL);
          if (ran_gpu) {
            double t_up0 = jyt_tensor_now_us();
            const float *src = (const float *)cf->storage->data;
            double *dst = (double *)out->storage->data;
            for (size_t i = 0; i < out->numel; i++) dst[i] = (double)src[i];
            jyt_tensor_last_convert_us += (jyt_tensor_now_us() - t_up0);
            jyt_tensor_last_backend = "metal_mps";
            jyt_tensor_last_fallback_reason = "staged_f64_to_f32_on_metal";
            jyt_tensor_last_policy_reason = "staged_f64_to_f32_on_metal";
          }
        }
        jyt_tensor_release(cf);
        jyt_tensor_release(bf);
        jyt_tensor_release(af);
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
  jyt_tensor_backends_ensure();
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

static JytTensor *jyt_tensor_scale_core(const JytTensor *a, double scalar) {
  jyt_tensor_backends_ensure();
  if (!isfinite(scalar)) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.scale: non-finite scalar");
    return NULL;
  }
  JytTensor *out = jyt_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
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
    if (a->device_pref != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_vsmul_f) {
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
    if (a->device_pref != JYT_TENSOR_DEV_SCALAR && jyt_tb.vdsp_vsmul_d) {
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

static JytTensor *jyt_tensor_softmax_core(const JytTensor *a) {
  jyt_tensor_backends_ensure();
  if (a->ndim == 0 || a->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.softmax expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  JytTensor *out = jyt_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const JytTensor *ua = ac ? ac : a;
  size_t cols = (size_t)a->shape[a->ndim - 1];
  size_t rows = (cols > 0) ? (a->numel / cols) : 0u;

#if defined(__APPLE__)
  int want_gpu = (a->device_pref == JYT_TENSOR_DEV_GPU) ||
                 (a->device_pref == JYT_TENSOR_DEV_AUTO && a->dtype == JYT_TENSOR_F32 &&
                  jyt_tb.metal_available && a->numel >= 262144u);
  if (want_gpu && jyt_tb.metal_available && a->dtype == JYT_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    void *mIn = (ua->offset == 0 && ua->storage->is_metal_shared) ? ua->storage->mtl_buffer : NULL;
    void *mOut = out->storage->is_metal_shared ? out->storage->mtl_buffer : NULL;
    if (jyt_metal_mps_softmax_f32(rows, cols, pa, mIn, pc, mOut)) {
      jyt_tensor_last_backend = "metal_mps";
      jyt_tensor_release(ac);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
    if (a->device_pref == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(ac);
      jyt_tensor_release(out);
      jyt_runtime_error("tensor.softmax: Metal MPS softmax failed on explicit Device.gpu()");
      return NULL;
    }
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
      if (a->device_pref != JYT_TENSOR_DEV_SCALAR && jyt_tb.vvexpf_fn && cols <= (size_t)INT_MAX) {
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
      if (a->device_pref != JYT_TENSOR_DEV_SCALAR && jyt_tb.vvexp_fn && cols <= (size_t)INT_MAX) {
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
  jyt_tensor_last_backend = (a->device_pref == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : (jyt_tb.accelerate_available ? "accelerate_amx" : "cpu_c11");
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

static JytTensor *jyt_tensor_layer_norm_core(const JytTensor *a, double eps) {
  if (a->ndim == 0 || a->dtype == JYT_TENSOR_I64) {
    jyt_runtime_error("tensor.layer_norm expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  JytTensor *out = jyt_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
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
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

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

  uint8_t dev = q->device_pref;
  if (k->device_pref == JYT_TENSOR_DEV_GPU || v->device_pref == JYT_TENSOR_DEV_GPU) dev = JYT_TENSOR_DEV_GPU;
  int64_t out_shape[3];
  if (q->ndim == 2) { out_shape[0] = (int64_t)Tq; out_shape[1] = (int64_t)Dv; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)Tq; out_shape[2] = (int64_t)Dv; }

  JytTensor *out = jyt_tensor_alloc_new(q->ndim, out_shape, q->dtype, dev, (Tq == 0 || Tk == 0 || Dv == 0));
  if (!out) return NULL;
  if (batch == 0 || Tq == 0 || Tk == 0 || D == 0 || Dv == 0) {
    jyt_tensor_last_backend = "empty";
    return out;
  }

  JytTensor *qc = q->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(q, q->dtype, dev);
  JytTensor *kc = k->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(k, k->dtype, dev);
  JytTensor *vc = v->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(v, v->dtype, dev);
  const JytTensor *uq = qc ? qc : q;
  const JytTensor *uk = kc ? kc : k;
  const JytTensor *uv = vc ? vc : v;
  double scale = 1.0 / sqrt((double)D);
  size_t work_ops = 2u * batch * Tq * Tk * (D + Dv);

#if defined(__APPLE__)
  int gpu_dtype = (q->dtype == JYT_TENSOR_F32 || q->dtype == JYT_TENSOR_F16);
  int want_gpu = (dev == JYT_TENSOR_DEV_GPU) ||
                 (dev == JYT_TENSOR_DEV_AUTO && gpu_dtype && jyt_tb.metal_available && work_ops >= 4000000u);
  if (want_gpu) {
    int ran_gpu = 0;
    if (jyt_metal_shaders_ensure()) {
      if (gpu_dtype) {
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
            jyt_tensor_last_backend = (q->dtype == JYT_TENSOR_F16) ? "metal_flash_attn_f16" : "metal_flash_attn";
          }
        }
        jyt_mtl_release_list_drain(&rlist);
        if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
      } else if (dev == JYT_TENSOR_DEV_GPU) {
        /* Explicit GPU on f64/bf16: stage to f32 Metal FlashAttention-2 (Guardrail #1). */
        JytTensor *qf = jyt_tensor_make_contiguous_copy(uq, JYT_TENSOR_F32, JYT_TENSOR_DEV_GPU);
        JytTensor *kf = jyt_tensor_make_contiguous_copy(uk, JYT_TENSOR_F32, JYT_TENSOR_DEV_GPU);
        JytTensor *vf = jyt_tensor_make_contiguous_copy(uv, JYT_TENSOR_F32, JYT_TENSOR_DEV_GPU);
        JytTensor *of = (qf && kf && vf) ? jyt_tensor_flash_attention_core(qf, kf, vf, causal) : NULL;
        if (of) {
          for (size_t i = 0; i < out->numel; i++) {
            jyt_tensor_write_elem_f64(out, i, (double)((const float *)of->storage->data)[i]);
          }
          ran_gpu = 1;
          jyt_tensor_last_backend = "metal_flash_attn";
        }
        jyt_tensor_release(of); jyt_tensor_release(vf); jyt_tensor_release(kf); jyt_tensor_release(qf);
      }
    }
    if (ran_gpu) goto done;
    if (dev == JYT_TENSOR_DEV_GPU) {
      jyt_tensor_release(qc); jyt_tensor_release(kc); jyt_tensor_release(vc); jyt_tensor_release(out);
      jyt_runtime_error("tensor.flash_attention: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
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
  jyt_tensor_last_backend = (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar_flash_attn" : "cpu_tiled_flash_attn";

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

static JytTensor *jyt_tensor_rms_norm_core(const JytTensor *x, const JytTensor *w, double eps) {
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
  uint8_t dev = x->device_pref;
  JytTensor *out = jyt_tensor_alloc_new(x->ndim, x->shape, x->dtype, dev, 0);
  if (!out || x->numel == 0) return out;
  JytTensor *xc = x->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(x, x->dtype, dev);
  JytTensor *wc = (w && !w->is_contiguous) ? jyt_tensor_make_contiguous_copy(w, w->dtype, dev) : NULL;
  const JytTensor *ux = xc ? xc : x;
  const JytTensor *uw = wc ? wc : w;

#if defined(__APPLE__)
  int gpu_dtype = (x->dtype == JYT_TENSOR_F32 || x->dtype == JYT_TENSOR_F16);
  int want_gpu = (dev == JYT_TENSOR_DEV_GPU) ||
                 (dev == JYT_TENSOR_DEV_AUTO && gpu_dtype && jyt_tb.metal_available && x->numel >= 131072u);
  if (want_gpu && gpu_dtype && jyt_metal_shaders_ensure()) {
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
        jyt_tensor_last_backend = (x->dtype == JYT_TENSOR_F16) ? "metal_rms_norm_f16" : "metal_rms_norm";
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
  jyt_tensor_last_backend = (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
  jyt_tensor_release(xc);
  jyt_tensor_release(wc);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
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
  uint8_t dev = (res->device_pref == JYT_TENSOR_DEV_GPU) ? JYT_TENSOR_DEV_GPU : x->device_pref;
  JytTensor *out = jyt_tensor_alloc_new(x->ndim, x->shape, x->dtype, dev, 0);
  if (!out || x->numel == 0) return out;
  JytTensor *xc = x->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(x, x->dtype, dev);
  JytTensor *rc = res->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(res, res->dtype, dev);
  JytTensor *gc = (gamma && !gamma->is_contiguous) ? jyt_tensor_make_contiguous_copy(gamma, gamma->dtype, dev) : NULL;
  JytTensor *bc = (beta && !beta->is_contiguous) ? jyt_tensor_make_contiguous_copy(beta, beta->dtype, dev) : NULL;
  const JytTensor *ux = xc ? xc : x;
  const JytTensor *ur = rc ? rc : res;
  const JytTensor *ug = gc ? gc : gamma;
  const JytTensor *ub = bc ? bc : beta;

#if defined(__APPLE__)
  int gpu_dtype = (x->dtype == JYT_TENSOR_F32 || x->dtype == JYT_TENSOR_F16);
  int want_gpu = (dev == JYT_TENSOR_DEV_GPU) ||
                 (dev == JYT_TENSOR_DEV_AUTO && gpu_dtype && jyt_tb.metal_available && x->numel >= 131072u);
  if (want_gpu && gpu_dtype && jyt_metal_shaders_ensure()) {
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
        jyt_tensor_last_backend = "metal_layer_norm_residual";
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
  jyt_tensor_last_backend = (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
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

static JytTensor *jyt_tensor_silu_core(const JytTensor *a) {
  jyt_tensor_backends_ensure();
  if (!jyt_tensor_is_float_dtype(a->dtype)) {
    jyt_runtime_error("tensor.silu expects a floating-point tensor");
    return NULL;
  }
  JytTensor *out = jyt_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out || a->numel == 0) return out;
  JytTensor *ac = a->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const JytTensor *ua = ac ? ac : a;
#if defined(__APPLE__)
  int gpu_dtype = (a->dtype == JYT_TENSOR_F32 || a->dtype == JYT_TENSOR_F16);
  if ((a->device_pref == JYT_TENSOR_DEV_GPU || (a->device_pref == JYT_TENSOR_DEV_AUTO && a->numel >= 131072u)) &&
      gpu_dtype && jyt_metal_shaders_ensure()) {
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
        jyt_tensor_last_backend = "metal_silu";
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) {
      jyt_tensor_release(ac);
      if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
      return out;
    }
  }
#endif
  for (size_t i = 0; i < a->numel; i++) {
    double x = jyt_tensor_read_elem_f64(ua, ua->offset + i);
    jyt_tensor_write_elem_f64(out, i, x / (1.0 + exp(-x)));
  }
  jyt_tensor_last_backend = (a->device_pref == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
  jyt_tensor_release(ac);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
}

JytValue *jyt_llvm_tensor_silu_value(JytValue *a_v) {
  JytTensor *a = jyt_tensor_require(a_v, "silu");
  if (!a) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_tensor_value_take(jyt_tensor_silu_core(a)));
}

static JytTensor *jyt_tensor_swiglu_core(const JytTensor *gate, const JytTensor *up) {
  jyt_tensor_backends_ensure();
  if (!jyt_tensor_same_shape(gate, up) || gate->dtype != up->dtype || !jyt_tensor_is_float_dtype(gate->dtype)) {
    jyt_runtime_error("tensor.swiglu expects matching floating-point gate and up tensors");
    return NULL;
  }
  uint8_t dev = (up->device_pref == JYT_TENSOR_DEV_GPU) ? JYT_TENSOR_DEV_GPU : gate->device_pref;
  JytTensor *out = jyt_tensor_alloc_new(gate->ndim, gate->shape, gate->dtype, dev, 0);
  if (!out || gate->numel == 0) return out;
  JytTensor *gc = gate->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(gate, gate->dtype, dev);
  JytTensor *uc = up->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(up, up->dtype, dev);
  const JytTensor *ug = gc ? gc : gate;
  const JytTensor *uu = uc ? uc : up;

#if defined(__APPLE__)
  int gpu_dtype = (gate->dtype == JYT_TENSOR_F32 || gate->dtype == JYT_TENSOR_F16);
  int want_gpu = (dev == JYT_TENSOR_DEV_GPU) ||
                 (dev == JYT_TENSOR_DEV_AUTO && gpu_dtype && jyt_tb.metal_available && gate->numel >= 131072u);
  if (want_gpu && gpu_dtype && jyt_metal_shaders_ensure()) {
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
        jyt_tensor_last_backend = (gate->dtype == JYT_TENSOR_F16) ? "metal_swiglu_f16" : "metal_swiglu";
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
  jyt_tensor_last_backend = (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
  jyt_tensor_release(gc);
  jyt_tensor_release(uc);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return NULL; }
  return out;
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

  double bc1 = 1.0 - pow(beta1, (double)step);
  double bc2 = 1.0 - pow(beta2, (double)step);
  double inv_bc1 = (bc1 > 0.0) ? (1.0 / bc1) : 1.0;
  double inv_bc2 = (bc2 > 0.0) ? (1.0 / bc2) : 1.0;
  uint8_t dev = p->device_pref;

  JytTensor *pc = p->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(p, p->dtype, dev);
  JytTensor *gc = g->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(g, g->dtype, dev);
  JytTensor *mc = m->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(m, m->dtype, dev);
  JytTensor *vc = v->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(v, v->dtype, dev);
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

  JytTensor *p_out = cow_p ? (jyt_tensor_retain(p), p) : jyt_tensor_alloc_new(p->ndim, p->shape, p->dtype, dev, 0);
  JytTensor *m_out = cow_m ? (jyt_tensor_retain(m), m) : jyt_tensor_alloc_new(m->ndim, m->shape, m->dtype, dev, 0);
  JytTensor *v_out = cow_v ? (jyt_tensor_retain(v), v) : jyt_tensor_alloc_new(v->ndim, v->shape, v->dtype, dev, 0);
  if (!p_out || !m_out || !v_out) {
    jyt_tensor_release(pc); jyt_tensor_release(gc); jyt_tensor_release(mc); jyt_tensor_release(vc);
    jyt_tensor_release(p_out); jyt_tensor_release(m_out); jyt_tensor_release(v_out);
    return jyt_llvm_box_value(jyt_nil());
  }

  int ran_gpu = 0;
#if defined(__APPLE__)
  if ((dev == JYT_TENSOR_DEV_GPU || (dev == JYT_TENSOR_DEV_AUTO && p->numel >= 131072u)) &&
      p->dtype == JYT_TENSOR_F32 && jyt_metal_shaders_ensure() && jyt_tb.pso_adamw_f32) {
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
        jyt_tensor_last_backend = "metal_adamw";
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
    jyt_tensor_last_backend = (dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused_adamw";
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
  JytTensor *q = jyt_tensor_require(q_v, "dequantize");
  if (!q) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_tensor_is_quant_dtype(q->dtype)) {
    jyt_runtime_error("tensor.dequantize expects a qint8 or qint4 tensor");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytTensor *out = jyt_tensor_alloc_new(q->ndim, q->shape, JYT_TENSOR_F32, q->device_pref, 0);
  if (!out || q->numel == 0) return jyt_llvm_box_value(jyt_tensor_value_take(out));

  size_t cols = (size_t)q->shape[q->ndim - 1];
  size_t rows = (cols > 0) ? (q->numel / cols) : 0u;
  uint32_t gs = q->storage->q_group_size ? q->storage->q_group_size : 32u;
  size_t num_groups = (cols + gs - 1u) / gs;

#if defined(__APPLE__)
  if ((q->device_pref == JYT_TENSOR_DEV_GPU || (q->device_pref == JYT_TENSOR_DEV_AUTO && q->numel >= 131072u)) &&
      jyt_metal_shaders_ensure()) {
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
        jyt_tensor_last_backend = (q->dtype == JYT_TENSOR_QINT8) ? "metal_dequant_qint8" : "metal_dequant_qint4";
      }
    }
    jyt_mtl_release_list_drain(&rlist);
    if (jyt_tb.pool_pop && pool) jyt_tb.pool_pop(pool);
    if (ran) return jyt_llvm_box_value(jyt_tensor_value_take(out));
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
  jyt_tensor_last_backend = "cpu_dequant";
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

/* Fused on-the-fly dequantizing quantized GEMM/GEMV: X[M,K] (or [B,M,K]) @ Q_weight[K,N] -> Y[M,N] (f32). */
JytValue *jyt_llvm_tensor_matmul_quantized_value(JytValue *x_v, JytValue *qw_v) {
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

  uint8_t dev = x->device_pref;
  if (qw->device_pref == JYT_TENSOR_DEV_GPU) dev = JYT_TENSOR_DEV_GPU;
  else if (dev == JYT_TENSOR_DEV_AUTO && qw->device_pref != JYT_TENSOR_DEV_AUTO) dev = qw->device_pref;

  int64_t out_shape[3];
  if (x->ndim == 2) { out_shape[0] = (int64_t)M; out_shape[1] = (int64_t)N; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)M; out_shape[2] = (int64_t)N; }

  JytTensor *out = jyt_tensor_alloc_new(x->ndim, out_shape, JYT_TENSOR_F32, dev, (M == 0 || N == 0 || K == 0));
  if (!out) return jyt_llvm_box_value(jyt_nil());
  if (batch == 0 || M == 0 || N == 0 || K == 0) return jyt_llvm_box_value(jyt_tensor_value_take(out));

  JytTensor *xf = (x->dtype == JYT_TENSOR_F32 && x->is_contiguous) ? NULL : jyt_tensor_make_contiguous_copy(x, JYT_TENSOR_F32, dev);
  const JytTensor *ux = xf ? xf : x;
  uint32_t gs = qw->storage->q_group_size ? qw->storage->q_group_size : 32u;
  size_t num_groups = (N + gs - 1u) / gs;
  size_t flops = 2u * batch * M * N * K;

#if defined(__APPLE__)
  int want_gpu = (dev == JYT_TENSOR_DEV_GPU) ||
                 (dev == JYT_TENSOR_DEV_AUTO && jyt_tb.metal_available && flops >= 2000000u);
  if (want_gpu) {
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
          jyt_tensor_last_backend = (qw->dtype == JYT_TENSOR_QINT8) ? "metal_matmul_qint8" : "metal_matmul_qint4";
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
  jyt_tensor_last_backend = (qw->dtype == JYT_TENSOR_QINT8) ? "cpu_matmul_qint8" : "cpu_matmul_qint4";
  jyt_tensor_release(xf);
  jyt_tensor_cooperative_yield(flops);
  if (!jyt_tensor_check_finite_buffer(out)) { jyt_tensor_release(out); return jyt_llvm_box_value(jyt_nil()); }
  return jyt_llvm_box_value(jyt_tensor_value_take(out));
}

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

  int env_forced = 0;
  if (!jyt_tensor_apply_env_device_override(&inferred_dev, &env_forced)) goto fail_cleanup;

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

  const char *graph_policy_reason = "";
  int want_gpu = 0;
  if (inferred_dev == JYT_TENSOR_DEV_CPU) {
    graph_policy_reason = env_forced ? "env_forced_cpu" : "forced_cpu";
  } else if (inferred_dev == JYT_TENSOR_DEV_SCALAR) {
    graph_policy_reason = env_forced ? "env_forced_scalar" : "forced_scalar";
  } else if (inferred_dev == JYT_TENSOR_DEV_GPU) {
    want_gpu = 1;
    graph_policy_reason = env_forced ? "env_forced_gpu" : "forced_gpu";
  } else {
#if defined(__APPLE__)
    if (!jyt_tb.metal_available) {
      graph_policy_reason = "no_gpu_available";
    } else if (!all_gpu_dtype) {
      graph_policy_reason = (first_dtype == JYT_TENSOR_F64) ? "unsupported_dtype_f64_on_metal" : "unsupported_dtype_on_gpu";
    } else if (jyt_tb.mtl_max_buffer_length > 0u && graph_peak_buf_bytes > (double)jyt_tb.mtl_max_buffer_length) {
      graph_policy_reason = "exceeds_gpu_buffer_limit";
    } else if (compute_ops == 0u) {
      graph_policy_reason = "auto_cpu_graph_small_work";
    } else {
      /* Roofline cost model for fused Metal DAG vs sequential CPU graph. */
      double cpu_graph_us = 15.0;
      if (jyt_tb.accelerate_available) {
        if (has_f16) {
          cpu_graph_us += ((graph_matmul_io_bytes + graph_elem_bytes) / 1.5e3) + (graph_matmul_flops / 3.8e6);
        } else {
          cpu_graph_us += (graph_matmul_flops / 3.8e6) + (graph_matmul_io_bytes / 1.5e5) + (graph_elem_bytes / 3.0e4);
        }
      } else {
        cpu_graph_us += (graph_matmul_flops / 3.0e5) + ((graph_matmul_io_bytes + graph_elem_bytes) / 2.5e4);
      }
      double metal_graph_us = 450.0 + ((double)compute_ops * 25.0)
                            + (graph_matmul_flops / (has_f16 ? 2.8e7 : 1.4e7))
                            + (graph_elem_bytes / 2.5e5)
                            + (graph_non_resident_bytes / 3.0e4);
      double margin = (graph_non_resident_bytes > 262144.0) ? 1.30 : 1.15;
      if (cpu_graph_us > metal_graph_us * margin) {
        want_gpu = 1;
        graph_policy_reason = (graph_non_resident_bytes <= 262144.0) ? "auto_metal_graph_fused" : "auto_metal_graph_dense";
      } else {
        want_gpu = 0;
        graph_policy_reason = (graph_elem_ops < 65536.0 && graph_matmul_flops < 5.0e7)
          ? "auto_cpu_graph_small_work"
          : "auto_cpu_small_work";
      }
    }
#else
    (void)has_f16;
    (void)first_dtype;
    (void)graph_matmul_flops;
    (void)graph_matmul_io_bytes;
    (void)graph_elem_ops;
    (void)graph_elem_bytes;
    (void)graph_non_resident_bytes;
    (void)graph_peak_buf_bytes;
    graph_policy_reason = "no_gpu_available";
#endif
  }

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
        atomic_store_explicit(&jyt_tb.metal_graph_warm, 1, memory_order_release);
        ran_gpu_graph = 1;
        jyt_tensor_last_backend = "metal_graph_fused";
        jyt_tensor_last_fallback_reason = "";
        jyt_tensor_last_policy_reason = graph_policy_reason;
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
  } else if (inferred_dev == JYT_TENSOR_DEV_GPU && !all_gpu_dtype) {
    jyt_runtime_error("tensor.graph_eval: explicit Device.gpu() graph requires f32 or f16 tensors");
    goto fail_cleanup;
  }
#else
  (void)all_gpu_dtype;
  if (inferred_dev == JYT_TENSOR_DEV_GPU && !jyt_tensor_gpu_available()) {
    jyt_runtime_error("tensor.graph_eval: explicit Device.gpu() requested but no GPU backend is available");
    goto fail_cleanup;
  }
#endif

  if (!ran_gpu_graph) {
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
        case JYT_GOP_ADD:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 0, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_SUB:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 1, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_MUL:        res = tb ? jyt_tensor_binop_core_dev(ta, tb, 2, JYT_TENSOR_DEV_CPU) : NULL; break;
        case JYT_GOP_SCALE:      res = jyt_tensor_scale_core(ta, sc[i]); break;
        case JYT_GOP_RELU:       res = jyt_tensor_relu_core_dev(ta, JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_GELU:       res = jyt_tensor_gelu_core_dev(ta, JYT_TENSOR_DEV_CPU); break;
        case JYT_GOP_SILU:       res = jyt_tensor_silu_core(ta); break;
        case JYT_GOP_SWIGLU:     res = tb ? jyt_tensor_swiglu_core(ta, tb) : NULL; break;
        case JYT_GOP_RMS_NORM:   res = jyt_tensor_rms_norm_core(ta, tb, sc[i]); break;
        case JYT_GOP_LAYER_NORM: res = jyt_tensor_layer_norm_core(ta, sc[i]); break;
        case JYT_GOP_SOFTMAX:    res = jyt_tensor_softmax_core(ta); break;
        default: break;
      }
      if (!res) goto fail_cleanup;
      vals[i] = res;
    }
    if (want_gpu) graph_policy_reason = "gpu_kernel_failed";
    jyt_tensor_last_backend = (inferred_dev == JYT_TENSOR_DEV_SCALAR) ? "cpu_scalar_graph" : "cpu_graph_fused";
    jyt_tensor_last_dtype = jyt_tensor_dtype_name(first_dtype);
    jyt_tensor_last_device_req = jyt_tensor_device_name(inferred_dev);
    jyt_tensor_last_fallback_reason = graph_policy_reason;
    jyt_tensor_last_policy_reason = graph_policy_reason;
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

  uint8_t dev = t->device_pref;
  int env_forced = 0;
  if (!jyt_tensor_apply_env_device_override(&dev, &env_forced)) return jyt_llvm_box_value(jyt_nil());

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
    jyt_tensor_last_backend = "empty";
    jyt_tensor_last_fallback_reason = "empty_input";
    jyt_tensor_last_policy_reason = "empty_input";
    return jyt_llvm_box_value(jyt_tensor_value_take(out));
  }

  JytTensor *tc = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, dev == JYT_TENSOR_DEV_GPU ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU);
  const JytTensor *u = tc ? tc : t;
  const char *reason = "";
  int want_gpu = 0;

#if defined(__APPLE__)
  int gpu_dtype = (u->dtype == JYT_TENSOR_F32 || u->dtype == JYT_TENSOR_F16);
  if (dev == JYT_TENSOR_DEV_CPU) {
    reason = env_forced ? "env_forced_cpu" : "forced_cpu";
  } else if (dev == JYT_TENSOR_DEV_SCALAR) {
    reason = env_forced ? "env_forced_scalar" : "forced_scalar";
  } else if (dev == JYT_TENSOR_DEV_GPU) {
    if (jyt_tb.metal_available && gpu_dtype) {
      want_gpu = 1;
      reason = env_forced ? "env_forced_gpu" : "forced_gpu";
    } else {
      reason = "unsupported_dtype_on_gpu";
    }
  } else if (jyt_tb.metal_available && gpu_dtype) {
    /* Near-data GPU reduction wins on large multi-row resident buffers; CPU wins on small/1-row scans. */
    size_t numel = rows * cols;
    int resident = (u->offset == 0 && u->storage->is_metal_shared);
    if (rows >= 64u && numel >= (u->dtype == JYT_TENSOR_F16 ? 262144u : (resident ? 1048576u : 2097152u))) {
      want_gpu = 1;
      reason = resident ? "auto_metal_device_resident" : "auto_metal_dense_threshold";
    } else {
      reason = "auto_cpu_small_work";
    }
  } else {
    reason = jyt_tb.metal_available ? "unsupported_dtype_on_gpu" : "no_gpu_available";
  }

  if (want_gpu) {
    int saw_nan = 0;
    if (jyt_metal_argmax_rows(u, out, &saw_nan)) {
      jyt_tensor_release(tc);
      if (saw_nan) {
        jyt_tensor_release(out);
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.argmax_rows: input contains NaN");
        return jyt_llvm_box_value(jyt_nil());
      }
      jyt_tensor_last_backend = "metal_argmax_rows";
      jyt_tensor_last_fallback_reason = "";
      jyt_tensor_last_policy_reason = reason;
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
#else
  (void)want_gpu;
  if (dev == JYT_TENSOR_DEV_CPU) reason = env_forced ? "env_forced_cpu" : "forced_cpu";
  else if (dev == JYT_TENSOR_DEV_SCALAR) reason = env_forced ? "env_forced_scalar" : "forced_scalar";
  else reason = "no_gpu_available";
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

  uint8_t dev = t->device_pref;
  int env_forced = 0;
  if (!jyt_tensor_apply_env_device_override(&dev, &env_forced)) return jyt_llvm_box_value(jyt_nil());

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
    jyt_tensor_last_backend = "empty";
    jyt_tensor_last_fallback_reason = "empty_input";
    jyt_tensor_last_policy_reason = "empty_input";
    JytJsonObject *obj = jyt_json_object_new();
    jyt_json_object_set_take(obj, "indices", jyt_tensor_value_take(out_idx));
    jyt_json_object_set_take(obj, "values", jyt_tensor_value_take(out_val));
    return jyt_llvm_box_value(jyt_json_value_take(obj));
  }

  JytTensor *tc = t->is_contiguous ? NULL : jyt_tensor_make_contiguous_copy(t, t->dtype, dev == JYT_TENSOR_DEV_GPU ? JYT_TENSOR_DEV_GPU : JYT_TENSOR_DEV_CPU);
  const JytTensor *u = tc ? tc : t;
  const char *reason = "";
  int want_gpu = 0;

#if defined(__APPLE__)
  int gpu_ok_dtype_k = ((u->dtype == JYT_TENSOR_F32 || u->dtype == JYT_TENSOR_F16) && k <= 32u);
  if (dev == JYT_TENSOR_DEV_CPU) {
    reason = env_forced ? "env_forced_cpu" : "forced_cpu";
  } else if (dev == JYT_TENSOR_DEV_SCALAR) {
    reason = env_forced ? "env_forced_scalar" : "forced_scalar";
  } else if (dev == JYT_TENSOR_DEV_GPU) {
    if (jyt_tb.metal_available && gpu_ok_dtype_k) {
      want_gpu = 1;
      reason = env_forced ? "env_forced_gpu" : "forced_gpu";
    } else {
      reason = (k > 32u) ? "auto_cpu_large_k" : "unsupported_dtype_on_gpu";
    }
  } else if (jyt_tb.metal_available && gpu_ok_dtype_k) {
    size_t numel = rows * cols;
    int resident = (u->offset == 0 && u->storage->is_metal_shared);
    if (rows >= 64u && numel >= (u->dtype == JYT_TENSOR_F16 ? 131072u : (resident ? 524288u : 1048576u))) {
      want_gpu = 1;
      reason = resident ? "auto_metal_device_resident" : "auto_metal_dense_threshold";
    } else {
      reason = "auto_cpu_small_work";
    }
  } else {
    reason = !jyt_tb.metal_available ? "no_gpu_available" : ((k > 32u) ? "auto_cpu_large_k" : "unsupported_dtype_on_gpu");
  }

  if (want_gpu) {
    int saw_nan = 0;
    if (jyt_metal_top_k_rows(u, k, out_idx, out_val, &saw_nan)) {
      jyt_tensor_release(tc);
      if (saw_nan) {
        jyt_tensor_release(out_idx);
        jyt_tensor_release(out_val);
        jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "tensor.top_k_rows: input contains NaN");
        return jyt_llvm_box_value(jyt_nil());
      }
      jyt_tensor_last_backend = "metal_top_k_rows";
      jyt_tensor_last_fallback_reason = "";
      jyt_tensor_last_policy_reason = reason;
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
#else
  (void)want_gpu;
  if (dev == JYT_TENSOR_DEV_CPU) reason = env_forced ? "env_forced_cpu" : "forced_cpu";
  else if (dev == JYT_TENSOR_DEV_SCALAR) reason = env_forced ? "env_forced_scalar" : "forced_scalar";
  else reason = "no_gpu_available";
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

#endif /* JYT_RT_IN_TENSOR */
