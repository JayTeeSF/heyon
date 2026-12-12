// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Hey Tensor & Hardware Acceleration PAL (Phase 1: v0.99.619a)
 *
 * Modular archive member (hey_rt_member_tensor.o in libhey_rt.a):
 *   - Programs that do NOT import stdlib:Tensor / Matrix / NeuralNetwork /
 *     Transformer never pull this object and link 0 GPU/BLAS libraries.
 *   - Pure C11 (-Wall -Wextra -Werror clean on Clang and GCC 13+).
 *   - Lazy dlopen for Apple Accelerate (AMX), Apple Metal 4 + MPS Unified
 *     Memory (MTLResourceStorageModeShared via pure-C objc_msgSend), Linux
 *     OpenBLAS, NVIDIA CUDA/cuBLAS, and Vulkan device discovery.
 *   - Immutable value semantics with atomic RC (L-ACT-36 cross-actor zero-copy
 *     safe), L-LAN-18 finiteness enforcement, and cooperative L-ACT-37 yields.
 * ============================================================================ */

#if HEY_RT_IN_TENSOR

#define HEY_TENSOR_MAX_DIMS 32

typedef enum {
  HEY_TENSOR_F32   = 0,
  HEY_TENSOR_F64   = 1,
  HEY_TENSOR_I64   = 2,
  HEY_TENSOR_F16   = 3,
  HEY_TENSOR_BF16  = 4,
  HEY_TENSOR_QINT8 = 5,
  HEY_TENSOR_QINT4 = 6
} HeyTensorDType;

typedef enum {
  HEY_TENSOR_DEV_AUTO   = 0,
  HEY_TENSOR_DEV_CPU    = 1,
  HEY_TENSOR_DEV_GPU    = 2,
  HEY_TENSOR_DEV_SCALAR = 3
} HeyTensorDevice;

typedef struct HeyTensorStorage {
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
} HeyTensorStorage;

struct HeyTensor {
  atomic_size_t refs;
  HeyTensorStorage *storage;
  uint8_t dtype;
  uint8_t device_pref;
  uint8_t ndim;
  uint8_t is_contiguous;
  size_t offset;
  size_t numel;
  int64_t shape[HEY_TENSOR_MAX_DIMS];
  int64_t strides[HEY_TENSOR_MAX_DIMS];
};

static _Thread_local const char *hey_tensor_last_backend = "none";
static _Thread_local const char *hey_tensor_last_fallback_reason = "";
static _Thread_local const char *hey_tensor_last_dtype = "none";
static _Thread_local const char *hey_tensor_last_device_req = "none";
static _Thread_local double hey_tensor_last_setup_us = 0.0;
static _Thread_local double hey_tensor_last_convert_us = 0.0;
static _Thread_local double hey_tensor_last_sync_us = 0.0;

static inline double hey_tensor_now_us(void) {
  return (double)hey_now_ns() * 0.001;
}

/* ----------------------------------------------------------------------------
 * Lazy dlopen hardware backend table (initialized once, 0 link-time deps)
 * ---------------------------------------------------------------------------- */

enum {
  HEY_CBLAS_ROW_MAJOR = 101,
  HEY_CBLAS_NO_TRANS  = 111,
  HEY_CBLAS_TRANS     = 112
};

typedef void (*HeyCblasSgemmFn)(int order, int transA, int transB,
                                int M, int N, int K,
                                float alpha, const float *A, int lda,
                                const float *B, int ldb,
                                float beta, float *C, int ldc);
typedef void (*HeyCblasDgemmFn)(int order, int transA, int transB,
                                int M, int N, int K,
                                double alpha, const double *A, int lda,
                                const double *B, int ldb,
                                double beta, double *C, int ldc);

#if defined(__APPLE__)
#if defined(__aarch64__)
typedef bool HeyObjcBool;
#else
typedef signed char HeyObjcBool;
#endif
typedef void (*HeyVdspVaddFFn)(const float *, long, const float *, long, float *, long, unsigned long);
typedef void (*HeyVdspVaddDFn)(const double *, long, const double *, long, double *, long, unsigned long);
typedef void (*HeyVdspVsubFFn)(const float *, long, const float *, long, float *, long, unsigned long);
typedef void (*HeyVdspVsubDFn)(const double *, long, const double *, long, double *, long, unsigned long);
typedef void (*HeyVdspVmulFFn)(const float *, long, const float *, long, float *, long, unsigned long);
typedef void (*HeyVdspVmulDFn)(const double *, long, const double *, long, double *, long, unsigned long);
typedef void (*HeyVdspVsmulFFn)(const float *, long, const float *, float *, long, unsigned long);
typedef void (*HeyVdspVsmulDFn)(const double *, long, const double *, double *, long, unsigned long);
typedef void (*HeyVdspSveFFn)(const float *, long, float *, unsigned long);
typedef void (*HeyVdspSveDFn)(const double *, long, double *, unsigned long);
typedef void (*HeyVdspMtransFFn)(const float *, long, float *, long, unsigned long, unsigned long);
typedef void (*HeyVdspMtransDFn)(const double *, long, double *, long, unsigned long, unsigned long);
typedef void (*HeyVvexpfFn)(float *, const float *, const int *);
typedef void (*HeyVvexpFn)(double *, const double *, const int *);

typedef void *(*HeyObjcGetClassFn)(const char *);
typedef void *(*HeySelRegisterFn)(const char *);
typedef void *(*HeyAutoreleasePushFn)(void);
typedef void (*HeyAutoreleasePopFn)(void *);
typedef void *(*HeyMtlCreateDefaultDeviceFn)(void);

#define HEY_MPS_DATA_TYPE_FLOAT32  0x10000020u
#define HEY_MPS_DATA_TYPE_FLOAT16  0x10000010u
#define HEY_MPS_DATA_TYPE_BFLOAT16 0x90000010u

#ifndef HEY_MTL_SIZE_DEFINED
#define HEY_MTL_SIZE_DEFINED
typedef struct HeyMtlSize {
  size_t width;
  size_t height;
  size_t depth;
} HeyMtlSize;
#endif
#endif /* __APPLE__ */

#if defined(__linux__)
typedef int (*HeyCudaGetDeviceCountFn)(int *);
typedef int (*HeyCudaMallocFn)(void **, size_t);
typedef int (*HeyCudaFreeFn)(void *);
typedef int (*HeyCudaMemcpyFn)(void *, const void *, size_t, int);
typedef int (*HeyCudaDeviceSyncFn)(void);
typedef int (*HeyCublasCreateFn)(void **);
typedef int (*HeyCublasSgemmFn)(void *, int, int, int, int, int,
                                const float *, const float *, int,
                                const float *, int,
                                const float *, float *, int);
typedef int (*HeyCublasDgemmFn)(void *, int, int, int, int, int,
                                const double *, const double *, int,
                                const double *, int,
                                const double *, double *, int);
#endif

typedef struct HeyTensorBackends {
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

  HeyCblasSgemmFn cblas_sgemm;
  HeyCblasDgemmFn cblas_dgemm;

#if defined(__APPLE__)
  HeyVdspVaddFFn vdsp_vadd_f;
  HeyVdspVaddDFn vdsp_vadd_d;
  HeyVdspVsubFFn vdsp_vsub_f;
  HeyVdspVsubDFn vdsp_vsub_d;
  HeyVdspVmulFFn vdsp_vmul_f;
  HeyVdspVmulDFn vdsp_vmul_d;
  HeyVdspVsmulFFn vdsp_vsmul_f;
  HeyVdspVsmulDFn vdsp_vsmul_d;
  HeyVdspSveFFn vdsp_sve_f;
  HeyVdspSveDFn vdsp_sve_d;
  HeyVdspMtransFFn vdsp_mtrans_f;
  HeyVdspMtransDFn vdsp_mtrans_d;
  HeyVvexpfFn vvexpf_fn;
  HeyVvexpFn vvexp_fn;

  void *objc_msgSend_ptr;
  HeyObjcGetClassFn objc_getClass;
  HeySelRegisterFn sel_registerName;
  HeyAutoreleasePushFn pool_push;
  HeyAutoreleasePopFn pool_pop;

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
#endif

#if defined(__linux__)
  HeyCudaGetDeviceCountFn cuda_get_device_count;
  HeyCudaMallocFn cuda_malloc;
  HeyCudaFreeFn cuda_free;
  HeyCudaMemcpyFn cuda_memcpy;
  HeyCudaDeviceSyncFn cuda_sync;
  HeyCublasCreateFn cublas_create;
  HeyCublasSgemmFn cublas_sgemm;
  HeyCublasDgemmFn cublas_dgemm;
  void *cublas_handle;
  pthread_mutex_t cublas_mutex;
#endif
} HeyTensorBackends;

static HeyTensorBackends hey_tb;
static pthread_once_t hey_tb_once = PTHREAD_ONCE_INIT;

#if defined(__APPLE__)
static void hey_objc_release(void *obj) {
  if (!obj || !hey_tb.objc_msgSend_ptr || !hey_tb.sel_release) return;
  typedef void (*ReleaseFn)(void *, void *);
  ((ReleaseFn)hey_tb.objc_msgSend_ptr)(obj, hey_tb.sel_release);
}

static void *hey_metal_new_shared_buffer(size_t length) {
  if (!hey_tb.metal_available || !hey_tb.mtl_device || !hey_tb.sel_newBufferWithLengthOptions) return NULL;
  if (hey_tb.mtl_max_buffer_length > 0u && (uint64_t)length > hey_tb.mtl_max_buffer_length) return NULL;
  typedef void *(*NewBufFn)(void *, void *, size_t, size_t);
  return ((NewBufFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_device, hey_tb.sel_newBufferWithLengthOptions, length, 0u);
}
#endif

static void hey_tensor_backends_init_impl(void) {
  memset(&hey_tb, 0, sizeof(hey_tb));
  snprintf(hey_tb.gpu_name, sizeof(hey_tb.gpu_name), "%s", "none");

#if defined(__APPLE__) && !defined(_WIN32)
  /* 1. Lazy dlopen Apple Accelerate (AMX cblas_sgemm / cblas_dgemm / vDSP / vForce). */
  void *acc = dlopen("/System/Library/Frameworks/Accelerate.framework/Accelerate", RTLD_LAZY | RTLD_LOCAL);
  if (acc) {
    hey_tb.cblas_sgemm = (HeyCblasSgemmFn)dlsym(acc, "cblas_sgemm");
    hey_tb.cblas_dgemm = (HeyCblasDgemmFn)dlsym(acc, "cblas_dgemm");
    hey_tb.vdsp_vadd_f = (HeyVdspVaddFFn)dlsym(acc, "vDSP_vadd");
    hey_tb.vdsp_vadd_d = (HeyVdspVaddDFn)dlsym(acc, "vDSP_vaddD");
    hey_tb.vdsp_vsub_f = (HeyVdspVsubFFn)dlsym(acc, "vDSP_vsub");
    hey_tb.vdsp_vsub_d = (HeyVdspVsubDFn)dlsym(acc, "vDSP_vsubD");
    hey_tb.vdsp_vmul_f = (HeyVdspVmulFFn)dlsym(acc, "vDSP_vmul");
    hey_tb.vdsp_vmul_d = (HeyVdspVmulDFn)dlsym(acc, "vDSP_vmulD");
    hey_tb.vdsp_vsmul_f = (HeyVdspVsmulFFn)dlsym(acc, "vDSP_vsmul");
    hey_tb.vdsp_vsmul_d = (HeyVdspVsmulDFn)dlsym(acc, "vDSP_vsmulD");
    hey_tb.vdsp_sve_f = (HeyVdspSveFFn)dlsym(acc, "vDSP_sve");
    hey_tb.vdsp_sve_d = (HeyVdspSveDFn)dlsym(acc, "vDSP_sveD");
    hey_tb.vdsp_mtrans_f = (HeyVdspMtransFFn)dlsym(acc, "vDSP_mtrans");
    hey_tb.vdsp_mtrans_d = (HeyVdspMtransDFn)dlsym(acc, "vDSP_mtransD");
    hey_tb.vvexpf_fn = (HeyVvexpfFn)dlsym(acc, "vvexpf");
    hey_tb.vvexp_fn = (HeyVvexpFn)dlsym(acc, "vvexp");
    if (hey_tb.cblas_sgemm && hey_tb.cblas_dgemm) {
      hey_tb.accelerate_available = 1;
    }
  }

  /* 2. Lazy dlopen Metal + MetalPerformanceShaders via pure-C libobjc. */
  void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY | RTLD_LOCAL);
  void *mtl = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_LAZY | RTLD_LOCAL);
  void *mps = dlopen("/System/Library/Frameworks/MetalPerformanceShaders.framework/MetalPerformanceShaders", RTLD_LAZY | RTLD_LOCAL);
  if (objc && mtl && mps) {
    hey_tb.objc_msgSend_ptr = dlsym(objc, "objc_msgSend");
    hey_tb.objc_getClass = (HeyObjcGetClassFn)dlsym(objc, "objc_getClass");
    hey_tb.sel_registerName = (HeySelRegisterFn)dlsym(objc, "sel_registerName");
    hey_tb.pool_push = (HeyAutoreleasePushFn)dlsym(objc, "objc_autoreleasePoolPush");
    hey_tb.pool_pop = (HeyAutoreleasePopFn)dlsym(objc, "objc_autoreleasePoolPop");
    HeyMtlCreateDefaultDeviceFn create_dev = (HeyMtlCreateDefaultDeviceFn)dlsym(mtl, "MTLCreateSystemDefaultDevice");

    if (hey_tb.objc_msgSend_ptr && hey_tb.objc_getClass && hey_tb.sel_registerName && create_dev) {
      void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
      hey_tb.sel_alloc = hey_tb.sel_registerName("alloc");
      hey_tb.sel_release = hey_tb.sel_registerName("release");
      hey_tb.sel_name = hey_tb.sel_registerName("name");
      hey_tb.sel_utf8String = hey_tb.sel_registerName("UTF8String");
      hey_tb.sel_stringWithUTF8String = hey_tb.sel_registerName("stringWithUTF8String:");
      hey_tb.sel_hasUnifiedMemory = hey_tb.sel_registerName("hasUnifiedMemory");
      hey_tb.sel_recommendedMaxWorkingSetSize = hey_tb.sel_registerName("recommendedMaxWorkingSetSize");
      hey_tb.sel_maxBufferLength = hey_tb.sel_registerName("maxBufferLength");
      hey_tb.sel_newCommandQueue = hey_tb.sel_registerName("newCommandQueue");
      hey_tb.sel_newBufferWithLengthOptions = hey_tb.sel_registerName("newBufferWithLength:options:");
      hey_tb.sel_contents = hey_tb.sel_registerName("contents");
      hey_tb.sel_commandBuffer = hey_tb.sel_registerName("commandBuffer");
      hey_tb.sel_commit = hey_tb.sel_registerName("commit");
      hey_tb.sel_waitUntilCompleted = hey_tb.sel_registerName("waitUntilCompleted");
      hey_tb.sel_error = hey_tb.sel_registerName("error");
      hey_tb.sel_rowBytesForColumnsDataType = hey_tb.sel_registerName("rowBytesForColumns:dataType:");
      hey_tb.sel_matrixDescriptor2D = hey_tb.sel_registerName("matrixDescriptorWithRows:columns:rowBytes:dataType:");
      hey_tb.sel_matrixDescriptor3D = hey_tb.sel_registerName("matrixDescriptorWithRows:columns:matrices:rowBytes:matrixBytes:dataType:");
      hey_tb.sel_initWithBufferDescriptor = hey_tb.sel_registerName("initWithBuffer:descriptor:");
      hey_tb.sel_initMatmul = hey_tb.sel_registerName("initWithDevice:transposeLeft:transposeRight:resultRows:resultColumns:interiorColumns:alpha:beta:");
      hey_tb.sel_setBatchSize = hey_tb.sel_registerName("setBatchSize:");
      hey_tb.sel_encodeMatmul = hey_tb.sel_registerName("encodeToCommandBuffer:leftMatrix:rightMatrix:resultMatrix:");
      hey_tb.sel_initWithDevice = hey_tb.sel_registerName("initWithDevice:");
      hey_tb.sel_encodeSoftmax = hey_tb.sel_registerName("encodeToCommandBuffer:inputMatrix:resultMatrix:");

      hey_tb.sel_newLibraryWithSource = hey_tb.sel_registerName("newLibraryWithSource:options:error:");
      hey_tb.sel_newFunctionWithName = hey_tb.sel_registerName("newFunctionWithName:");
      hey_tb.sel_newComputePipelineState = hey_tb.sel_registerName("newComputePipelineStateWithFunction:error:");
      hey_tb.sel_computeCommandEncoder = hey_tb.sel_registerName("computeCommandEncoder");
      hey_tb.sel_setComputePipelineState = hey_tb.sel_registerName("setComputePipelineState:");
      hey_tb.sel_setBufferOffsetAtIndex = hey_tb.sel_registerName("setBuffer:offset:atIndex:");
      hey_tb.sel_setBytesLengthAtIndex = hey_tb.sel_registerName("setBytes:length:atIndex:");
      hey_tb.sel_dispatchThreads = hey_tb.sel_registerName("dispatchThreads:threadsPerThreadgroup:");
      hey_tb.sel_dispatchThreadgroups = hey_tb.sel_registerName("dispatchThreadgroups:threadsPerThreadgroup:");
      hey_tb.sel_endEncoding = hey_tb.sel_registerName("endEncoding");

      hey_tb.cls_nsstring = hey_tb.objc_getClass("NSString");
      hey_tb.cls_mps_desc = hey_tb.objc_getClass("MPSMatrixDescriptor");
      hey_tb.cls_mps_matrix = hey_tb.objc_getClass("MPSMatrix");
      hey_tb.cls_mps_matmul = hey_tb.objc_getClass("MPSMatrixMultiplication");
      hey_tb.cls_mps_softmax = hey_tb.objc_getClass("MPSMatrixSoftMax");

      /* 3. Lazy dlopen MetalPerformanceShadersGraph (MPSGraph availability probe). */
      void *mpsg = dlopen("/System/Library/Frameworks/MetalPerformanceShadersGraph.framework/MetalPerformanceShadersGraph", RTLD_LAZY | RTLD_LOCAL);
      if (mpsg) {
        hey_tb.cls_mps_graph = hey_tb.objc_getClass("MPSGraph");
        if (hey_tb.cls_mps_graph) hey_tb.mpsgraph_available = 1;
      }

      void *dev = create_dev();
      if (dev && hey_tb.cls_mps_desc && hey_tb.cls_mps_matrix && hey_tb.cls_mps_matmul) {
        typedef void *(*ObjNoArgFn)(void *, void *);
        typedef const char *(*CstrNoArgFn)(void *, void *);
        typedef HeyObjcBool (*BoolNoArgFn)(void *, void *);
        typedef uint64_t (*U64NoArgFn)(void *, void *);

        void *queue = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(dev, hey_tb.sel_newCommandQueue);
        if (queue) {
          hey_tb.mtl_device = dev;
          hey_tb.mtl_queue = queue;
          hey_tb.metal_available = 1;
          void *ns_name = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(dev, hey_tb.sel_name);
          if (ns_name) {
            const char *cname = ((CstrNoArgFn)hey_tb.objc_msgSend_ptr)(ns_name, hey_tb.sel_utf8String);
            if (cname && cname[0]) snprintf(hey_tb.gpu_name, sizeof(hey_tb.gpu_name), "%s", cname);
          }
          hey_tb.unified_memory = ((BoolNoArgFn)hey_tb.objc_msgSend_ptr)(dev, hey_tb.sel_hasUnifiedMemory) ? 1 : 0;
          hey_tb.gpu_memory_bytes = ((U64NoArgFn)hey_tb.objc_msgSend_ptr)(dev, hey_tb.sel_recommendedMaxWorkingSetSize);
          hey_tb.mtl_max_buffer_length = hey_tb.sel_maxBufferLength
            ? ((U64NoArgFn)hey_tb.objc_msgSend_ptr)(dev, hey_tb.sel_maxBufferLength)
            : 0u;
        } else {
          hey_objc_release(dev);
        }
      }
      if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    }
  }
#elif defined(__linux__) && !defined(_WIN32)
  /* 1. Lazy dlopen OpenBLAS for CPU GEMM. */
  const char *blas_names[] = {"libopenblas.so.0", "libopenblas.so", "libblas.so.3", NULL};
  for (int i = 0; blas_names[i]; i++) {
    void *h = dlopen(blas_names[i], RTLD_LAZY | RTLD_LOCAL);
    if (h) {
      HeyCblasSgemmFn sf = (HeyCblasSgemmFn)dlsym(h, "cblas_sgemm");
      HeyCblasDgemmFn df = (HeyCblasDgemmFn)dlsym(h, "cblas_dgemm");
      if (sf && df) {
        hey_tb.cblas_sgemm = sf;
        hey_tb.cblas_dgemm = df;
        hey_tb.openblas_available = 1;
        break;
      }
    }
  }

  /* 2. Lazy dlopen NVIDIA CUDA + cuBLAS (0 DT_NEEDED). */
  pthread_mutex_init(&hey_tb.cublas_mutex, NULL);
  const char *cudart_names[] = {"libcudart.so", "libcudart.so.12", "libcudart.so.11", NULL};
  const char *cublas_names[] = {"libcublas.so", "libcublas.so.12", "libcublas.so.11", NULL};
  void *hcrt = NULL, *hcbl = NULL;
  for (int i = 0; cudart_names[i] && !hcrt; i++) hcrt = dlopen(cudart_names[i], RTLD_LAZY | RTLD_LOCAL);
  for (int i = 0; cublas_names[i] && !hcbl; i++) hcbl = dlopen(cublas_names[i], RTLD_LAZY | RTLD_LOCAL);
  if (hcrt && hcbl) {
    hey_tb.cuda_get_device_count = (HeyCudaGetDeviceCountFn)dlsym(hcrt, "cudaGetDeviceCount");
    hey_tb.cuda_malloc = (HeyCudaMallocFn)dlsym(hcrt, "cudaMalloc");
    hey_tb.cuda_free = (HeyCudaFreeFn)dlsym(hcrt, "cudaFree");
    hey_tb.cuda_memcpy = (HeyCudaMemcpyFn)dlsym(hcrt, "cudaMemcpy");
    hey_tb.cuda_sync = (HeyCudaDeviceSyncFn)dlsym(hcrt, "cudaDeviceSynchronize");
    hey_tb.cublas_create = (HeyCublasCreateFn)dlsym(hcbl, "cublasCreate_v2");
    hey_tb.cublas_sgemm = (HeyCublasSgemmFn)dlsym(hcbl, "cublasSgemm_v2");
    hey_tb.cublas_dgemm = (HeyCublasDgemmFn)dlsym(hcbl, "cublasDgemm_v2");
    int dev_count = 0;
    if (hey_tb.cuda_get_device_count && hey_tb.cuda_malloc && hey_tb.cuda_free &&
        hey_tb.cuda_memcpy && hey_tb.cublas_create && hey_tb.cublas_sgemm && hey_tb.cublas_dgemm &&
        hey_tb.cuda_get_device_count(&dev_count) == 0 && dev_count > 0 &&
        hey_tb.cublas_create(&hey_tb.cublas_handle) == 0) {
      hey_tb.cuda_available = 1;
      snprintf(hey_tb.gpu_name, sizeof(hey_tb.gpu_name), "CUDA GPU (%d device%s)", dev_count, dev_count == 1 ? "" : "s");
    }
  }

  /* 3. Lazy dlopen Vulkan probe (device availability discovery). */
  const char *vk_names[] = {"libvulkan.so.1", "libvulkan.so", NULL};
  for (int i = 0; vk_names[i]; i++) {
    void *hvk = dlopen(vk_names[i], RTLD_LAZY | RTLD_LOCAL);
    if (hvk && dlsym(hvk, "vkCreateInstance") && dlsym(hvk, "vkEnumeratePhysicalDevices")) {
      hey_tb.vulkan_available = 1;
      if (!hey_tb.cuda_available) {
        snprintf(hey_tb.gpu_name, sizeof(hey_tb.gpu_name), "%s", "Vulkan GPU");
      }
      break;
    }
  }
#endif
}

static inline void hey_tensor_backends_ensure(void) {
  pthread_once(&hey_tb_once, hey_tensor_backends_init_impl);
}

static inline int hey_tensor_gpu_available(void) {
  hey_tensor_backends_ensure();
  return hey_tb.metal_available || hey_tb.cuda_available;
}

static inline void hey_tensor_cooperative_yield(size_t work_ops) {
  if (work_ops >= 4000000u && hey_rt_actor_ops && hey_rt_actor_ops->fiber_preempt_yield) {
    hey_rt_actor_ops->fiber_preempt_yield();
  }
}

/* ----------------------------------------------------------------------------
 * IEEE-754 FP16 (binary16) & BF16 (bfloat16) Exact Bit-Level Conversions (C11)
 * ---------------------------------------------------------------------------- */

static inline uint16_t hey_f32_to_f16(float f) {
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

static inline float hey_f16_to_f32(uint16_t h) {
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

static inline uint16_t hey_f32_to_bf16(float f) {
  uint32_t u = 0;
  memcpy(&u, &f, sizeof(u));
  if ((u & 0x7FFFFFFFu) > 0x7F800000u) return (uint16_t)((u >> 16u) | 0x0040u);
  uint32_t rounding = 0x7FFFu + ((u >> 16u) & 1u);
  return (uint16_t)((u + rounding) >> 16u);
}

static inline float hey_bf16_to_f32(uint16_t b) {
  uint32_t u = ((uint32_t)b) << 16u;
  float out = 0.0f;
  memcpy(&out, &u, sizeof(out));
  return out;
}

static inline int hey_f16_is_finite(uint16_t h) {
  return (h & 0x7C00u) != 0x7C00u;
}

static inline int hey_bf16_is_finite(uint16_t b) {
  return (b & 0x7F80u) != 0x7F80u;
}

static inline int hey_tensor_is_float_dtype(uint8_t dtype) {
  return dtype == HEY_TENSOR_F32 || dtype == HEY_TENSOR_F64 ||
         dtype == HEY_TENSOR_F16 || dtype == HEY_TENSOR_BF16;
}

static inline int hey_tensor_is_quant_dtype(uint8_t dtype) {
  return dtype == HEY_TENSOR_QINT8 || dtype == HEY_TENSOR_QINT4;
}

/* ----------------------------------------------------------------------------
 * Storage & Tensor lifecycle (atomic RC, 64B aligned / Metal Unified Memory)
 * ---------------------------------------------------------------------------- */

static inline size_t hey_tensor_dtype_size(uint8_t dtype) {
  if (dtype == HEY_TENSOR_F32) return sizeof(float);
  if (dtype == HEY_TENSOR_F64) return sizeof(double);
  if (dtype == HEY_TENSOR_F16 || dtype == HEY_TENSOR_BF16) return sizeof(uint16_t);
  if (dtype == HEY_TENSOR_QINT8 || dtype == HEY_TENSOR_QINT4) return sizeof(uint8_t);
  return sizeof(int64_t);
}

static inline int hey_tensor_storage_byte_len_checked(size_t count, uint8_t dtype, size_t *byte_len_out) {
  if (dtype == HEY_TENSOR_QINT4) {
    if (count > SIZE_MAX - 1u) return 0;
    size_t bl = (count + 1u) / 2u;
    if (bl > SIZE_MAX - 64u) return 0;
    *byte_len_out = bl;
    return 1;
  }
  size_t esize = hey_tensor_dtype_size(dtype);
  if (esize > 0u && count > (SIZE_MAX - 64u) / esize) return 0;
  *byte_len_out = count * esize;
  return 1;
}

static const char *hey_tensor_dtype_name(uint8_t dtype) {
  if (dtype == HEY_TENSOR_F32) return "f32";
  if (dtype == HEY_TENSOR_F64) return "f64";
  if (dtype == HEY_TENSOR_F16) return "f16";
  if (dtype == HEY_TENSOR_BF16) return "bf16";
  if (dtype == HEY_TENSOR_QINT8) return "qint8";
  if (dtype == HEY_TENSOR_QINT4) return "qint4";
  return "i64";
}

static const char *hey_tensor_device_name(uint8_t dev) {
  if (dev == HEY_TENSOR_DEV_CPU) return "cpu";
  if (dev == HEY_TENSOR_DEV_GPU) return "gpu";
  if (dev == HEY_TENSOR_DEV_SCALAR) return "scalar";
  return "auto";
}

static int hey_tensor_parse_dtype(const HeyValue *v, uint8_t *out) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == HEY_NIL) {
    *out = HEY_TENSOR_F64;
    return 1;
  }
  if (v->kind != HEY_STRING) {
    hey_runtime_error("tensor: dtype must be a String ('f16', 'bf16', 'f32', 'f64', or 'i64')");
    return 0;
  }
  const char *s = hey_string_value_data(v);
  size_t n = hey_string_value_length(v);
  if (n == 3 && memcmp(s, "f32", 3) == 0) { *out = HEY_TENSOR_F32; return 1; }
  if (n == 3 && memcmp(s, "f64", 3) == 0) { *out = HEY_TENSOR_F64; return 1; }
  if (n == 3 && memcmp(s, "i64", 3) == 0) { *out = HEY_TENSOR_I64; return 1; }
  if (n == 3 && memcmp(s, "f16", 3) == 0) { *out = HEY_TENSOR_F16; return 1; }
  if (n == 4 && memcmp(s, "bf16", 4) == 0) { *out = HEY_TENSOR_BF16; return 1; }
  hey_runtime_error("tensor: unsupported dtype (expected 'f16', 'bf16', 'f32', 'f64', or 'i64')");
  return 0;
}

static int hey_tensor_parse_device(const HeyValue *v, uint8_t *out) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind == HEY_NIL) {
    *out = HEY_TENSOR_DEV_AUTO;
    return 1;
  }
  if (v->kind != HEY_STRING) {
    hey_runtime_error("tensor: device must be a String ('auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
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
    /* Guardrail #1 (gpu_silent_cpu_fallback): explicit GPU request MUST fail loudly if absent. */
    if (n == 5 && memcmp(s, "metal", 5) == 0 && !hey_tb.metal_available) {
      hey_runtime_error("tensor: Device.metal() requested but Metal GPU backend is unavailable on this host");
      return 0;
    }
    if (n == 4 && memcmp(s, "cuda", 4) == 0 && !hey_tb.cuda_available) {
      hey_runtime_error("tensor: Device.cuda() requested but CUDA GPU backend is unavailable on this host");
      return 0;
    }
    if (!hey_tensor_gpu_available()) {
      hey_runtime_error("tensor: Device.gpu() requested but no GPU backend (Metal/CUDA) is available on this host");
      return 0;
    }
    *out = HEY_TENSOR_DEV_GPU;
    return 1;
  }
  hey_runtime_error("tensor: unknown device (expected 'auto', 'cpu', 'gpu', 'metal', 'cuda', or 'scalar')");
  return 0;
}

static HeyTensorStorage *hey_tensor_storage_alloc(size_t count, uint8_t dtype, uint8_t device_pref, int zero_init) {
  hey_tensor_backends_ensure();
  size_t byte_len = 0u;
  if (!hey_tensor_storage_byte_len_checked(count, dtype, &byte_len)) {
    hey_runtime_error("tensor: allocation byte size overflows size_t");
    return NULL;
  }
  size_t alloc_len = byte_len > 0 ? byte_len : 64u;
  HeyTensorStorage *st = (HeyTensorStorage *)hey_xmalloc(sizeof(HeyTensorStorage));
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
  int mtl_dtype_ok = (dtype == HEY_TENSOR_F32 || dtype == HEY_TENSOR_F16 ||
                      dtype == HEY_TENSOR_BF16 || dtype == HEY_TENSOR_QINT8 ||
                      dtype == HEY_TENSOR_QINT4);
  if (hey_tb.metal_available && mtl_dtype_ok &&
      (device_pref == HEY_TENSOR_DEV_GPU ||
       (device_pref == HEY_TENSOR_DEV_AUTO && alloc_len >= 16384u))) {
    typedef void *(*ContentsFn)(void *, void *);
    void *buf = hey_metal_new_shared_buffer(alloc_len);
    if (buf) {
      void *ptr = ((ContentsFn)hey_tb.objc_msgSend_ptr)(buf, hey_tb.sel_contents);
      if (ptr) {
        st->mtl_buffer = buf;
        st->data = ptr;
        st->is_metal_shared = 1;
        if (zero_init && byte_len > 0) memset(ptr, 0, byte_len);
        return st;
      }
      hey_objc_release(buf);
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
    hey_runtime_error("tensor: out of memory allocating aligned buffer");
    return NULL;
  }
  if (zero_init && byte_len > 0) memset(st->data, 0, byte_len);
  return st;
}

static int hey_tensor_storage_alloc_qscales(HeyTensorStorage *st, size_t scales_count, uint32_t group_size, uint8_t device_pref) {
  if (scales_count > (SIZE_MAX - 64u) / sizeof(uint16_t)) {
    hey_runtime_error("tensor: quantized scale buffer size overflows size_t");
    return 0;
  }
  size_t byte_len = scales_count * sizeof(uint16_t);
  size_t alloc_len = byte_len > 0 ? byte_len : 64u;
  st->q_group_size = group_size;
  st->q_scales_count = scales_count;
  st->q_scales_byte_len = byte_len;
#if defined(__APPLE__)
  if (hey_tb.metal_available && (device_pref == HEY_TENSOR_DEV_GPU || st->is_metal_shared)) {
    typedef void *(*ContentsFn)(void *, void *);
    void *buf = hey_metal_new_shared_buffer(alloc_len);
    if (buf) {
      void *ptr = ((ContentsFn)hey_tb.objc_msgSend_ptr)(buf, hey_tb.sel_contents);
      if (ptr) {
        st->q_scales_mtl_buffer = buf;
        st->q_scales = (uint16_t *)ptr;
        st->q_scales_metal_shared = 1;
        return 1;
      }
      hey_objc_release(buf);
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
    hey_runtime_error("tensor: out of memory allocating quantization scales");
    return 0;
  }
  return 1;
}

static inline void hey_tensor_storage_retain(HeyTensorStorage *st) {
  if (st) atomic_fetch_add_explicit(&st->refs, 1u, memory_order_relaxed);
}

static void hey_tensor_storage_release(HeyTensorStorage *st) {
  if (!st || atomic_fetch_sub_explicit(&st->refs, 1u, memory_order_acq_rel) != 1u) return;
#if defined(__APPLE__)
  if (st->is_metal_shared && st->mtl_buffer) {
    hey_objc_release(st->mtl_buffer);
    st->mtl_buffer = NULL;
    st->data = NULL;
  }
  if (st->q_scales_metal_shared && st->q_scales_mtl_buffer) {
    hey_objc_release(st->q_scales_mtl_buffer);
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

static void hey_tensor_retain(HeyTensor *t) {
  if (t) atomic_fetch_add_explicit(&t->refs, 1u, memory_order_relaxed);
}

static void hey_tensor_release(HeyTensor *t) {
  if (!t || atomic_fetch_sub_explicit(&t->refs, 1u, memory_order_acq_rel) != 1u) return;
  hey_tensor_storage_release(t->storage);
  free(t);
}

static inline double hey_tensor_read_elem_f64(const HeyTensor *t, size_t flat_idx) {
  if (t->dtype == HEY_TENSOR_F32) return (double)((const float *)t->storage->data)[flat_idx];
  if (t->dtype == HEY_TENSOR_F64) return ((const double *)t->storage->data)[flat_idx];
  if (t->dtype == HEY_TENSOR_F16) return (double)hey_f16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  if (t->dtype == HEY_TENSOR_BF16) return (double)hey_bf16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  return (double)((const int64_t *)t->storage->data)[flat_idx];
}

static inline void hey_tensor_write_elem_f64(HeyTensor *t, size_t flat_idx, double v) {
  if (t->dtype == HEY_TENSOR_F32) ((float *)t->storage->data)[flat_idx] = (float)v;
  else if (t->dtype == HEY_TENSOR_F64) ((double *)t->storage->data)[flat_idx] = v;
  else if (t->dtype == HEY_TENSOR_F16) ((uint16_t *)t->storage->data)[flat_idx] = hey_f32_to_f16((float)v);
  else if (t->dtype == HEY_TENSOR_BF16) ((uint16_t *)t->storage->data)[flat_idx] = hey_f32_to_bf16((float)v);
  else ((int64_t *)t->storage->data)[flat_idx] = (int64_t)v;
}

static inline int64_t hey_tensor_read_elem_i64(const HeyTensor *t, size_t flat_idx) {
  if (t->dtype == HEY_TENSOR_I64) return ((const int64_t *)t->storage->data)[flat_idx];
  if (t->dtype == HEY_TENSOR_F32) return (int64_t)((const float *)t->storage->data)[flat_idx];
  if (t->dtype == HEY_TENSOR_F16) return (int64_t)hey_f16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  if (t->dtype == HEY_TENSOR_BF16) return (int64_t)hey_bf16_to_f32(((const uint16_t *)t->storage->data)[flat_idx]);
  return (int64_t)((const double *)t->storage->data)[flat_idx];
}

static inline size_t hey_tensor_logical_to_storage_index(const HeyTensor *t, size_t linear) {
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

static int hey_tensor_check_contiguous(uint8_t ndim, const int64_t *shape, const int64_t *strides) {
  int64_t expected = 1;
  for (int d = (int)ndim - 1; d >= 0; d--) {
    if (shape[d] > 1 && strides[d] != expected) return 0;
    expected *= shape[d] > 0 ? shape[d] : 1;
  }
  return 1;
}

static int hey_tensor_compute_row_major_strides(uint8_t ndim, const int64_t *shape, int64_t *strides, size_t *numel_out) {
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

static HeyTensor *hey_tensor_alloc_new(uint8_t ndim, const int64_t *shape, uint8_t dtype, uint8_t device_pref, int zero_init) {
  if (ndim > HEY_TENSOR_MAX_DIMS) {
    hey_runtime_error("tensor: shape rank exceeds maximum (32)");
    return NULL;
  }
  int64_t strides[HEY_TENSOR_MAX_DIMS];
  size_t numel = 1u;
  for (uint8_t i = 0; i < ndim; i++) {
    if (shape[i] < 0) {
      hey_runtime_error("tensor: shape dimensions must be non-negative");
      return NULL;
    }
  }
  if (!hey_tensor_compute_row_major_strides(ndim, shape, strides, &numel)) {
    hey_runtime_error("tensor: shape element count overflows size_t");
    return NULL;
  }
  HeyTensorStorage *st = hey_tensor_storage_alloc(numel, dtype, device_pref, zero_init);
  if (!st) return NULL;
  HeyTensor *t = (HeyTensor *)hey_xmalloc(sizeof(HeyTensor));
  atomic_init(&t->refs, 1u);
  t->storage = st;
  t->dtype = dtype;
  t->device_pref = device_pref;
  t->ndim = ndim;
  t->is_contiguous = 1;
  t->offset = 0;
  t->numel = numel;
  for (uint8_t i = 0; i < ndim; i++) {
    t->shape[i] = shape[i];
    t->strides[i] = strides[i];
  }
  for (uint8_t i = ndim; i < HEY_TENSOR_MAX_DIMS; i++) {
    t->shape[i] = 0;
    t->strides[i] = 0;
  }
  return t;
}

static HeyTensor *hey_tensor_make_contiguous_copy(const HeyTensor *src, uint8_t target_dtype, uint8_t target_dev) {
  HeyTensor *dst = hey_tensor_alloc_new(src->ndim, src->shape, target_dtype, target_dev, 0);
  if (!dst) return NULL;
  size_t n = src->numel;
  if (n == 0) return dst;
  if (hey_tensor_is_quant_dtype(src->dtype) && src->dtype == target_dtype) {
    if (!hey_tensor_storage_alloc_qscales(dst->storage, src->storage->q_scales_count, src->storage->q_group_size, target_dev)) {
      hey_tensor_release(dst);
      return NULL;
    }
    if (dst->storage->byte_len > 0) memcpy(dst->storage->data, src->storage->data, dst->storage->byte_len);
    if (dst->storage->q_scales_byte_len > 0) memcpy(dst->storage->q_scales, src->storage->q_scales, dst->storage->q_scales_byte_len);
    return dst;
  }
  if (src->is_contiguous && src->dtype == target_dtype) {
    size_t es = hey_tensor_dtype_size(target_dtype);
    memcpy(dst->storage->data, (const char *)src->storage->data + src->offset * es, n * es);
    return dst;
  }
  if (target_dtype == HEY_TENSOR_F32) {
    float *out = (float *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = (float)hey_tensor_read_elem_f64(src, hey_tensor_logical_to_storage_index(src, i));
    }
  } else if (target_dtype == HEY_TENSOR_F64) {
    double *out = (double *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = hey_tensor_read_elem_f64(src, hey_tensor_logical_to_storage_index(src, i));
    }
  } else if (target_dtype == HEY_TENSOR_F16) {
    uint16_t *out = (uint16_t *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = hey_f32_to_f16((float)hey_tensor_read_elem_f64(src, hey_tensor_logical_to_storage_index(src, i)));
    }
  } else if (target_dtype == HEY_TENSOR_BF16) {
    uint16_t *out = (uint16_t *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = hey_f32_to_bf16((float)hey_tensor_read_elem_f64(src, hey_tensor_logical_to_storage_index(src, i)));
    }
  } else {
    int64_t *out = (int64_t *)dst->storage->data;
    for (size_t i = 0; i < n; i++) {
      out[i] = hey_tensor_read_elem_i64(src, hey_tensor_logical_to_storage_index(src, i));
    }
  }
  return dst;
}

static inline int hey_tensor_all_finite_f32(const float *p, size_t n) {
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

static inline int hey_tensor_all_finite_f64(const double *p, size_t n) {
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

static inline int hey_tensor_all_finite_u16_mask(const uint16_t *p, size_t n, uint16_t exp_mask) {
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

static int hey_tensor_check_finite_buffer(const HeyTensor *t) {
  if (t->dtype == HEY_TENSOR_I64 || t->numel == 0) return 1;
  if (hey_tensor_is_quant_dtype(t->dtype)) {
    if (!hey_tensor_all_finite_u16_mask(t->storage->q_scales, t->storage->q_scales_count, 0x7C00u)) {
      hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: quantized scale is infinity or NaN");
      return 0;
    }
    return 1;
  }
  if (t->is_contiguous) {
    if (t->dtype == HEY_TENSOR_F32) {
      const float *p = (const float *)t->storage->data + t->offset;
      if (!hey_tensor_all_finite_f32(p, t->numel)) {
        hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: float32 operation produced infinity or NaN");
        return 0;
      }
      return 1;
    }
    if (t->dtype == HEY_TENSOR_F16) {
      const uint16_t *p = (const uint16_t *)t->storage->data + t->offset;
      if (!hey_tensor_all_finite_u16_mask(p, t->numel, 0x7C00u)) {
        hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: float16 operation produced infinity or NaN");
        return 0;
      }
      return 1;
    }
    if (t->dtype == HEY_TENSOR_BF16) {
      const uint16_t *p = (const uint16_t *)t->storage->data + t->offset;
      if (!hey_tensor_all_finite_u16_mask(p, t->numel, 0x7F80u)) {
        hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: bfloat16 operation produced infinity or NaN");
        return 0;
      }
      return 1;
    }
    const double *p = (const double *)t->storage->data + t->offset;
    if (!hey_tensor_all_finite_f64(p, t->numel)) {
      hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: float64 operation produced infinity or NaN");
      return 0;
    }
    return 1;
  }
  for (size_t i = 0; i < t->numel; i++) {
    double v = hey_tensor_read_elem_f64(t, hey_tensor_logical_to_storage_index(t, i));
    if (!isfinite(v)) {
      hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: floating-point operation produced infinity or NaN");
      return 0;
    }
  }
  return 1;
}

/* ----------------------------------------------------------------------------
 * HeyRtTensorOps vtable (equal, to_cstr, append_json)
 * ---------------------------------------------------------------------------- */

static int hey_tensor_equal(HeyValue left, HeyValue right) {
  const HeyTensor *a = left.as.tensor_value;
  const HeyTensor *b = right.as.tensor_value;
  if (a == b) return 1;
  if (!a || !b) return 0;
  if (a->ndim != b->ndim || a->numel != b->numel || a->dtype != b->dtype) return 0;
  for (uint8_t d = 0; d < a->ndim; d++) {
    if (a->shape[d] != b->shape[d]) return 0;
  }
  if (hey_tensor_is_quant_dtype(a->dtype)) {
    if (a->storage->q_group_size != b->storage->q_group_size ||
        a->storage->byte_len != b->storage->byte_len ||
        a->storage->q_scales_byte_len != b->storage->q_scales_byte_len) return 0;
    if (a->storage->byte_len > 0 && memcmp(a->storage->data, b->storage->data, a->storage->byte_len) != 0) return 0;
    if (a->storage->q_scales_byte_len > 0 && memcmp(a->storage->q_scales, b->storage->q_scales, a->storage->q_scales_byte_len) != 0) return 0;
    return 1;
  }
  if (a->is_contiguous && b->is_contiguous && a->dtype == b->dtype) {
    if (a->dtype == HEY_TENSOR_I64) {
      const int64_t *pa = (const int64_t *)a->storage->data + a->offset;
      const int64_t *pb = (const int64_t *)b->storage->data + b->offset;
      return a->numel == 0 || memcmp(pa, pb, a->numel * sizeof(int64_t)) == 0;
    }
    if (a->dtype == HEY_TENSOR_F32) {
      const float *pa = (const float *)a->storage->data + a->offset;
      const float *pb = (const float *)b->storage->data + b->offset;
      for (size_t i = 0; i < a->numel; i++) if (pa[i] != pb[i]) return 0;
      return 1;
    }
    if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
      const uint16_t *pa = (const uint16_t *)a->storage->data + a->offset;
      const uint16_t *pb = (const uint16_t *)b->storage->data + b->offset;
      for (size_t i = 0; i < a->numel; i++) {
        float va = (a->dtype == HEY_TENSOR_F16) ? hey_f16_to_f32(pa[i]) : hey_bf16_to_f32(pa[i]);
        float vb = (b->dtype == HEY_TENSOR_F16) ? hey_f16_to_f32(pb[i]) : hey_bf16_to_f32(pb[i]);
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
    size_t ia = hey_tensor_logical_to_storage_index(a, i);
    size_t ib = hey_tensor_logical_to_storage_index(b, i);
    if (a->dtype == HEY_TENSOR_I64) {
      if (hey_tensor_read_elem_i64(a, ia) != hey_tensor_read_elem_i64(b, ib)) return 0;
    } else {
      if (hey_tensor_read_elem_f64(a, ia) != hey_tensor_read_elem_f64(b, ib)) return 0;
    }
  }
  return 1;
}

static char *hey_tensor_to_cstr(HeyTensor *t) {
  if (!t) return hey_strdup("#<tensor nil>");
  char buf[512];
  int pos = snprintf(buf, sizeof(buf), "#<tensor shape=[");
  for (uint8_t d = 0; d < t->ndim && pos < (int)sizeof(buf) - 48; d++) {
    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s%lld", d ? "," : "", (long long)t->shape[d]);
  }
  snprintf(buf + pos, sizeof(buf) - (size_t)pos, "] dtype=%s device=%s>",
           hey_tensor_dtype_name(t->dtype), hey_tensor_device_name(t->device_pref));
  return hey_strdup(buf);
}

static void hey_tensor_append_json_rec(HeyBuffer *buf, const HeyTensor *t, uint8_t dim, size_t base_off) {
  char num[64];
  if (dim == t->ndim) {
    if (t->dtype == HEY_TENSOR_I64) {
      snprintf(num, sizeof(num), "%lld", (long long)((const int64_t *)t->storage->data)[base_off]);
      hey_buffer_append(buf, num);
    } else {
      double v = hey_tensor_read_elem_f64(t, base_off);
      if (!hey_format_double_shortest(num, sizeof(num), v)) {
        hey_buffer_append(buf, "null");
      } else {
        hey_buffer_append(buf, num);
      }
    }
    return;
  }
  hey_buffer_append_char(buf, '[');
  int64_t n = t->shape[dim];
  int64_t stride = t->strides[dim];
  for (int64_t i = 0; i < n; i++) {
    if (i > 0) hey_buffer_append_char(buf, ',');
    hey_tensor_append_json_rec(buf, t, (uint8_t)(dim + 1), (size_t)((int64_t)base_off + i * stride));
  }
  hey_buffer_append_char(buf, ']');
}

static void hey_tensor_append_json(HeyBuffer *buffer, HeyTensor *tensor, int canonical) {
  (void)canonical;
  if (!tensor) { hey_buffer_append(buffer, "null"); return; }
  hey_tensor_append_json_rec(buffer, tensor, 0, tensor->offset);
}

static const HeyRtTensorOps hey_rt_tensor_ops_table = {
  hey_tensor_retain,
  hey_tensor_release,
  hey_tensor_equal,
  hey_tensor_to_cstr,
  hey_tensor_append_json
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void hey_tensor_ensure_ops(void) {
  if (__builtin_expect(hey_rt_tensor_ops == NULL, 0)) {
    hey_rt_tensor_ops = &hey_rt_tensor_ops_table;
  }
}

static HeyValue hey_tensor_value_take(HeyTensor *t) {
  hey_tensor_ensure_ops();
  HeyValue out;
  memset(&out, 0, sizeof(out));
  if (!t) return out;
  out.kind = HEY_TENSOR;
  out.as.tensor_value = t;
  return out;
}

static HeyTensor *hey_tensor_require(HeyValue *v, const char *op) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind != HEY_TENSOR || !v->as.tensor_value) {
    char msg[160];
    snprintf(msg, sizeof(msg), "tensor.%s expects a Tensor", op);
    hey_runtime_error(msg);
    return NULL;
  }
  return v->as.tensor_value;
}

static int hey_tensor_extract_number_f64(const HeyValue *v, double *out) {
  if (!v) return 0;
  if (((uintptr_t)v & 1u) != 0u) {
    *out = (double)hey_mi_decode_inline(v);
    return 1;
  }
  if (v->kind == HEY_FLOAT) {
    if (!isfinite(v->as.float_value)) {
      hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor: non-finite Float input");
      return 0;
    }
    *out = v->as.float_value;
    return 1;
  }
  if (v->kind == HEY_INT) {
    *out = (double)v->as.int_value;
    return 1;
  }
  return 0;
}

static int hey_tensor_extract_i64(const HeyValue *v, int64_t *out) {
  if (!v) return 0;
  if (((uintptr_t)v & 1u) != 0u) {
    *out = hey_mi_decode_inline(v);
    return 1;
  }
  if (v->kind == HEY_INT) { *out = (int64_t)v->as.int_value; return 1; }
  if (v->kind == HEY_FLOAT) { *out = (int64_t)v->as.float_value; return 1; }
  return 0;
}

static int hey_tensor_parse_shape(HeyValue *shape_val, uint8_t *ndim_out, int64_t *shape_out) {
  if (!shape_val || ((uintptr_t)shape_val & 1u) != 0u || shape_val->kind != HEY_ARRAY || !shape_val->as.array_value) {
    hey_runtime_error("tensor: shape must be an Array of non-negative integers");
    return 0;
  }
  HeyJsonArray *arr = shape_val->as.array_value;
  if (arr->count > HEY_TENSOR_MAX_DIMS) {
    hey_runtime_error("tensor: shape rank exceeds maximum (32)");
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
        hey_runtime_error("tensor: shape elements must be integers");
        return 0;
      }
      d = (int64_t)elem.as.int_value;
    } else {
      hey_runtime_error("tensor: shape elements must be integers");
      return 0;
    }
    if (d < 0) {
      hey_runtime_error("tensor: shape dimension cannot be negative");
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

/* ----------------------------------------------------------------------------
 * Core Tensor Matmul Dispatcher (2D & 3D batched, zero-copy transpose aware)
 * ---------------------------------------------------------------------------- */

static int hey_tensor_is_2d_transposed_contiguous(const HeyTensor *t) {
  return t->ndim == 2 && t->offset == 0 && t->strides[0] == 1 && t->strides[1] == t->shape[0];
}

static void hey_gemm_f16_bf16_scalar(const uint16_t *A, int transA, int lda,
                                     const uint16_t *B, int transB, int ldb,
                                     uint16_t *C, int ldc, int M, int N, int K,
                                     double alpha, int is_bf16) {
  for (int i = 0; i < M; i++) {
    for (int j = 0; j < N; j++) {
      double acc = 0.0;
      for (int k = 0; k < K; k++) {
        uint16_t ah = transA ? A[k * lda + i] : A[i * lda + k];
        uint16_t bh = transB ? B[j * ldb + k] : B[k * ldb + j];
        float av = is_bf16 ? hey_bf16_to_f32(ah) : hey_f16_to_f32(ah);
        float bv = is_bf16 ? hey_bf16_to_f32(bh) : hey_f16_to_f32(bh);
        acc += (double)av * (double)bv;
      }
      float res = (float)(acc * alpha);
      C[i * ldc + j] = is_bf16 ? hey_f32_to_bf16(res) : hey_f32_to_f16(res);
    }
  }
}

static HeyTensor *hey_tensor_matmul_core_ex(const HeyTensor *a, const HeyTensor *b, double alpha, size_t repeats) {
  hey_tensor_backends_ensure();
  if (repeats == 0) repeats = 1;
  if ((a->ndim != 2 && a->ndim != 3) || a->ndim != b->ndim) {
    hey_runtime_error("tensor.matmul expects two 2D [M,K]@[K,N] or two 3D [B,M,K]@[B,K,N] tensors");
    return NULL;
  }
  if (a->dtype != b->dtype || hey_tensor_is_quant_dtype(a->dtype)) {
    hey_runtime_error("tensor.matmul expects matching non-quantized dtypes (use Tensor.matmul_quantized for quantized weights)");
    return NULL;
  }

  size_t batch = (a->ndim == 3) ? (size_t)a->shape[0] : 1u;
  if (a->ndim == 3 && a->shape[0] != b->shape[0]) {
    hey_runtime_error("tensor.matmul batch dimension mismatch");
    return NULL;
  }
  size_t M = (size_t)a->shape[a->ndim - 2];
  size_t K = (size_t)a->shape[a->ndim - 1];
  size_t K2 = (size_t)b->shape[b->ndim - 2];
  size_t N = (size_t)b->shape[b->ndim - 1];
  if (K != K2) {
    hey_runtime_error("tensor.matmul inner dimension mismatch");
    return NULL;
  }

  uint8_t dev = a->device_pref;
  if (b->device_pref == HEY_TENSOR_DEV_GPU) dev = HEY_TENSOR_DEV_GPU;
  else if (dev == HEY_TENSOR_DEV_AUTO && b->device_pref != HEY_TENSOR_DEV_AUTO) dev = b->device_pref;

  hey_tensor_last_dtype = hey_tensor_dtype_name(a->dtype);
  hey_tensor_last_device_req = hey_tensor_device_name(dev);
  hey_tensor_last_fallback_reason = "";
  hey_tensor_last_setup_us = 0.0;
  hey_tensor_last_convert_us = 0.0;
  hey_tensor_last_sync_us = 0.0;

  int64_t out_shape[3];
  if (a->ndim == 3) {
    out_shape[0] = (int64_t)batch;
    out_shape[1] = (int64_t)M;
    out_shape[2] = (int64_t)N;
  } else {
    out_shape[0] = (int64_t)M;
    out_shape[1] = (int64_t)N;
  }

  double t_alloc0 = hey_tensor_now_us();
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, out_shape, a->dtype, dev, (M == 0 || N == 0 || K == 0));
  if (!out) return NULL;
  hey_tensor_last_setup_us += (hey_tensor_now_us() - t_alloc0);
  if (batch == 0 || M == 0 || N == 0 || K == 0) {
    hey_tensor_last_backend = "empty";
    hey_tensor_last_fallback_reason = "empty_input";
    return out;
  }

  /* Detect zero-copy transposed 2D views so BLAS/MPS consume them without copying! */
  int transA = (a->ndim == 2 && !a->is_contiguous && hey_tensor_is_2d_transposed_contiguous(a));
  int transB = (b->ndim == 2 && !b->is_contiguous && hey_tensor_is_2d_transposed_contiguous(b));
  double t_contig0 = hey_tensor_now_us();
  HeyTensor *ac = (a->is_contiguous || transA) ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, dev);
  HeyTensor *bc = (b->is_contiguous || transB) ? NULL : hey_tensor_make_contiguous_copy(b, b->dtype, dev);
  if (ac || bc) hey_tensor_last_convert_us += (hey_tensor_now_us() - t_contig0);
  const HeyTensor *ua = ac ? ac : a;
  const HeyTensor *ub = bc ? bc : b;
  int lda = transA ? (int)M : (int)K;
  int ldb = transB ? (int)K : (int)N;
  int ldc = (int)N;
  size_t flops = 2u * batch * M * N * K;

  int gpu_finite_status = 0;

  if (a->dtype == HEY_TENSOR_I64) {
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    const int64_t *pb = (const int64_t *)ub->storage->data + ub->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    for (size_t rep = 0; rep < repeats; rep++) {
      for (size_t bi = 0; bi < batch; bi++) {
        hey_gemm_i64_cpu(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K);
      }
    }
    hey_tensor_last_backend = "cpu_i64";
    if (dev == HEY_TENSOR_DEV_CPU) hey_tensor_last_fallback_reason = "forced_cpu";
    else if (dev == HEY_TENSOR_DEV_SCALAR) hey_tensor_last_fallback_reason = "forced_scalar";
    else if (hey_tb.metal_available) hey_tensor_last_fallback_reason = "unsupported_dtype_i64_on_metal";
    else if (hey_tb.cuda_available) hey_tensor_last_fallback_reason = "unsupported_dtype_i64_on_cuda";
    else hey_tensor_last_fallback_reason = "unsupported_dtype_i64";
    goto done;
  }

  if (dev == HEY_TENSOR_DEV_SCALAR) {
    for (size_t rep = 0; rep < repeats; rep++) {
      if (a->dtype == HEY_TENSOR_F32) {
        const float *pa = (const float *)ua->storage->data + ua->offset;
        const float *pb = (const float *)ub->storage->data + ub->offset;
        float *pc = (float *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          hey_gemm_f32_scalar(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, (float)alpha);
        }
      } else if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
        const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
        const uint16_t *pb = (const uint16_t *)ub->storage->data + ub->offset;
        uint16_t *pc = (uint16_t *)out->storage->data;
        int is_bf16 = (a->dtype == HEY_TENSOR_BF16);
        for (size_t bi = 0; bi < batch; bi++) {
          hey_gemm_f16_bf16_scalar(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, alpha, is_bf16);
        }
      } else {
        const double *pa = (const double *)ua->storage->data + ua->offset;
        const double *pb = (const double *)ub->storage->data + ub->offset;
        double *pc = (double *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          hey_gemm_f64_scalar(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, alpha);
        }
      }
    }
    hey_tensor_last_backend = "cpu_scalar";
    hey_tensor_last_fallback_reason = "forced_scalar";
    goto done;
  }

  /* Empirical M5 Ultra crossover law: single-op Metal commit+wait ~260us; GPU beats AMX at >= 5e8 FLOPs (or >= 2.5e8 for f16 / pipelined) or explicit GPU. */
  int gpu_dtype = (a->dtype == HEY_TENSOR_F32 || a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16 ||
                   (hey_tb.cuda_available && a->dtype == HEY_TENSOR_F64));
  size_t gpu_thresh = (a->dtype == HEY_TENSOR_F16 || repeats > 1) ? 250000000u : 500000000u;
  int want_gpu = (dev == HEY_TENSOR_DEV_GPU) ||
                 (dev == HEY_TENSOR_DEV_AUTO && gpu_dtype &&
                  hey_tensor_gpu_available() && (flops * repeats) >= gpu_thresh);

  if (want_gpu) {
    int ran_gpu = 0;
#if defined(__APPLE__)
    if (hey_tb.metal_available) {
      if (a->dtype == HEY_TENSOR_F32 || a->dtype == HEY_TENSOR_F16) {
        size_t es = hey_tensor_dtype_size(a->dtype);
        const void *pa = (const char *)ua->storage->data + ua->offset * es;
        const void *pb = (const char *)ub->storage->data + ub->offset * es;
        void *pc = out->storage->data;
        void *mA = (ua->offset == 0 && ua->storage->is_metal_shared) ? ua->storage->mtl_buffer : NULL;
        void *mB = (ub->offset == 0 && ub->storage->is_metal_shared) ? ub->storage->mtl_buffer : NULL;
        void *mC = out->storage->is_metal_shared ? out->storage->mtl_buffer : NULL;
        ran_gpu = hey_metal_mps_gemm_ex(a->dtype, batch, M, N, K, transA, transB, alpha,
                                        pa, mA, pb, mB, pc, mC, repeats, NULL, NULL, &gpu_finite_status);
        if (ran_gpu) {
          hey_tensor_last_backend = (a->dtype == HEY_TENSOR_F16)
            ? (repeats > 1 ? "metal_mps_f16_pipelined" : "metal_mps_f16")
            : (repeats > 1 ? "metal_mps_pipelined" : "metal_mps");
          hey_tensor_last_fallback_reason = "";
        }
      } else if (a->dtype == HEY_TENSOR_BF16) {
        ran_gpu = hey_metal_bf16_gemm(batch, M, N, K, transA, transB, alpha, ua, ub, out, repeats);
        if (ran_gpu) {
          hey_tensor_last_backend = repeats > 1 ? "metal_mps_bf16_pipelined" : "metal_mps_bf16";
          hey_tensor_last_fallback_reason = "";
        }
      } else if (dev == HEY_TENSOR_DEV_GPU) {
        /* Explicit Device.gpu() on f64: stage to Metal MPS f32 so GPU never silently runs on CPU. */
        double t_st0 = hey_tensor_now_us();
        HeyTensor *af = hey_tensor_make_contiguous_copy(ua, HEY_TENSOR_F32, HEY_TENSOR_DEV_GPU);
        HeyTensor *bf = hey_tensor_make_contiguous_copy(ub, HEY_TENSOR_F32, HEY_TENSOR_DEV_GPU);
        HeyTensor *cf = (af && bf) ? hey_tensor_alloc_new(a->ndim, out_shape, HEY_TENSOR_F32, HEY_TENSOR_DEV_GPU, 0) : NULL;
        hey_tensor_last_convert_us += (hey_tensor_now_us() - t_st0);
        if (af && bf && cf) {
          ran_gpu = hey_metal_mps_gemm_ex(HEY_TENSOR_F32, batch, M, N, K, 0, 0, alpha,
                                          af->storage->data, af->storage->mtl_buffer,
                                          bf->storage->data, bf->storage->mtl_buffer,
                                          cf->storage->data, cf->storage->mtl_buffer, repeats, NULL, NULL, NULL);
          if (ran_gpu) {
            double t_up0 = hey_tensor_now_us();
            const float *src = (const float *)cf->storage->data;
            double *dst = (double *)out->storage->data;
            for (size_t i = 0; i < out->numel; i++) dst[i] = (double)src[i];
            hey_tensor_last_convert_us += (hey_tensor_now_us() - t_up0);
            hey_tensor_last_backend = "metal_mps";
            hey_tensor_last_fallback_reason = "staged_f64_to_f32_on_metal";
          }
        }
        hey_tensor_release(cf);
        hey_tensor_release(bf);
        hey_tensor_release(af);
      }
    }
#elif defined(__linux__)
    if (hey_tb.cuda_available) {
      double t_st0 = hey_tensor_now_us();
      HeyTensor *ca = (transA || a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16)
        ? hey_tensor_make_contiguous_copy(a, (a->dtype == HEY_TENSOR_F64 ? HEY_TENSOR_F64 : HEY_TENSOR_F32), dev) : NULL;
      HeyTensor *cb = (transB || b->dtype == HEY_TENSOR_F16 || b->dtype == HEY_TENSOR_BF16)
        ? hey_tensor_make_contiguous_copy(b, (b->dtype == HEY_TENSOR_F64 ? HEY_TENSOR_F64 : HEY_TENSOR_F32), dev) : NULL;
      if (ca || cb) hey_tensor_last_convert_us += (hey_tensor_now_us() - t_st0);
      const HeyTensor *ga = ca ? ca : ua;
      const HeyTensor *gb = cb ? cb : ub;
      if (a->dtype == HEY_TENSOR_F64) {
        const double *pa = (const double *)ga->storage->data + ga->offset;
        const double *pb = (const double *)gb->storage->data + gb->offset;
        double *pc = (double *)out->storage->data;
        ran_gpu = 1;
        for (size_t rep = 0; rep < repeats && ran_gpu; rep++) {
          for (size_t bi = 0; bi < batch && ran_gpu; bi++) {
            ran_gpu = hey_cuda_cublas_gemm_f64(M, N, K, alpha, pa + bi * M * K, pb + bi * K * N, pc + bi * M * N);
          }
        }
        if (ran_gpu) {
          hey_tensor_last_backend = "cuda_cublas";
          hey_tensor_last_fallback_reason = "";
        }
      } else {
        HeyTensor *cf = (a->dtype == HEY_TENSOR_F32) ? NULL : hey_tensor_alloc_new(a->ndim, out_shape, HEY_TENSOR_F32, dev, 0);
        const float *pa = (const float *)ga->storage->data + ga->offset;
        const float *pb = (const float *)gb->storage->data + gb->offset;
        float *pc = cf ? (float *)cf->storage->data : (float *)out->storage->data;
        ran_gpu = 1;
        for (size_t rep = 0; rep < repeats && ran_gpu; rep++) {
          for (size_t bi = 0; bi < batch && ran_gpu; bi++) {
            ran_gpu = hey_cuda_cublas_gemm_f32(M, N, K, (float)alpha, pa + bi * M * K, pb + bi * K * N, pc + bi * M * N);
          }
        }
        if (ran_gpu && cf) {
          double t_dn0 = hey_tensor_now_us();
          uint16_t *dst = (uint16_t *)out->storage->data;
          for (size_t i = 0; i < out->numel; i++) {
            dst[i] = (a->dtype == HEY_TENSOR_BF16) ? hey_f32_to_bf16(pc[i]) : hey_f32_to_f16(pc[i]);
          }
          hey_tensor_last_convert_us += (hey_tensor_now_us() - t_dn0);
        }
        hey_tensor_release(cf);
        if (ran_gpu) {
          hey_tensor_last_backend = "cuda_cublas";
          hey_tensor_last_fallback_reason = "";
        }
      }
      hey_tensor_release(ca);
      hey_tensor_release(cb);
    }
#endif
    if (ran_gpu) goto done;
    if (dev == HEY_TENSOR_DEV_GPU) {
      /* Guardrail #1: explicit Device.gpu() fails loudly instead of silently running on CPU. */
      hey_tensor_release(ac);
      hey_tensor_release(bc);
      hey_tensor_release(out);
      hey_runtime_error("tensor.matmul: GPU kernel execution failed on explicit Device.gpu()");
      return NULL;
    }
  }

  /* Record exact fallback reason when executing on CPU / AMX / OpenBLAS. */
  if (dev == HEY_TENSOR_DEV_CPU) {
    hey_tensor_last_fallback_reason = "forced_cpu";
  } else if (want_gpu) {
    hey_tensor_last_fallback_reason = "gpu_kernel_failed";
  } else if (!hey_tensor_gpu_available()) {
    hey_tensor_last_fallback_reason = "no_gpu_available";
  } else if (!gpu_dtype) {
    if (a->dtype == HEY_TENSOR_F64 && hey_tb.metal_available) {
      hey_tensor_last_fallback_reason = "unsupported_dtype_f64_on_metal";
    } else {
      hey_tensor_last_fallback_reason = "unsupported_dtype_on_gpu";
    }
  } else {
    hey_tensor_last_fallback_reason = "below_gpu_flop_threshold";
  }

  /* CPU / AMX / OpenBLAS fast path (f16/bf16 convert through f32 AMX sgemm). */
  if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
    double t_cv0 = hey_tensor_now_us();
    HeyTensor *af = hey_tensor_make_contiguous_copy(a, HEY_TENSOR_F32, HEY_TENSOR_DEV_CPU);
    HeyTensor *bf = hey_tensor_make_contiguous_copy(b, HEY_TENSOR_F32, HEY_TENSOR_DEV_CPU);
    HeyTensor *cf = (af && bf) ? hey_tensor_alloc_new(a->ndim, out_shape, HEY_TENSOR_F32, HEY_TENSOR_DEV_CPU, 0) : NULL;
    hey_tensor_last_convert_us += (hey_tensor_now_us() - t_cv0);
    if (af && bf && cf) {
      const float *pa = (const float *)af->storage->data;
      const float *pb = (const float *)bf->storage->data;
      float *pc = (float *)cf->storage->data;
      for (size_t rep = 0; rep < repeats; rep++) {
        for (size_t bi = 0; bi < batch; bi++) {
          if (hey_tb.cblas_sgemm) {
            hey_tb.cblas_sgemm(HEY_CBLAS_ROW_MAJOR, HEY_CBLAS_NO_TRANS, HEY_CBLAS_NO_TRANS,
                               (int)M, (int)N, (int)K, (float)alpha,
                               pa + bi * M * K, (int)K, pb + bi * K * N, (int)N,
                               0.0f, pc + bi * M * N, (int)N);
          } else {
            hey_gemm_f32_blocked(pa + bi * M * K, 0, (int)K, pb + bi * K * N, 0, (int)N,
                                 pc + bi * M * N, (int)N, (int)M, (int)N, (int)K, (float)alpha);
          }
        }
      }
      uint16_t *dst = (uint16_t *)out->storage->data;
      for (size_t i = 0; i < out->numel; i++) {
        dst[i] = (a->dtype == HEY_TENSOR_BF16) ? hey_f32_to_bf16(pc[i]) : hey_f32_to_f16(pc[i]);
      }
      hey_tensor_last_backend = hey_tb.cblas_sgemm ? (hey_tb.accelerate_available ? "accelerate_amx" : "openblas") : "cpu_c11";
    }
    hey_tensor_release(cf);
    hey_tensor_release(bf);
    hey_tensor_release(af);
    goto done;
  }

  if (hey_tb.cblas_sgemm && hey_tb.cblas_dgemm) {
    int ctransA = transA ? HEY_CBLAS_TRANS : HEY_CBLAS_NO_TRANS;
    int ctransB = transB ? HEY_CBLAS_TRANS : HEY_CBLAS_NO_TRANS;
    for (size_t rep = 0; rep < repeats; rep++) {
      if (a->dtype == HEY_TENSOR_F32) {
        const float *pa = (const float *)ua->storage->data + ua->offset;
        const float *pb = (const float *)ub->storage->data + ub->offset;
        float *pc = (float *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          hey_tb.cblas_sgemm(HEY_CBLAS_ROW_MAJOR, ctransA, ctransB, (int)M, (int)N, (int)K,
                             (float)alpha, pa + bi * M * K, lda, pb + bi * K * N, ldb,
                             0.0f, pc + bi * M * N, ldc);
        }
      } else {
        const double *pa = (const double *)ua->storage->data + ua->offset;
        const double *pb = (const double *)ub->storage->data + ub->offset;
        double *pc = (double *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          hey_tb.cblas_dgemm(HEY_CBLAS_ROW_MAJOR, ctransA, ctransB, (int)M, (int)N, (int)K,
                             alpha, pa + bi * M * K, lda, pb + bi * K * N, ldb,
                             0.0, pc + bi * M * N, ldc);
        }
      }
    }
    hey_tensor_last_backend = hey_tb.accelerate_available ? "accelerate_amx" : "openblas";
  } else {
    for (size_t rep = 0; rep < repeats; rep++) {
      if (a->dtype == HEY_TENSOR_F32) {
        const float *pa = (const float *)ua->storage->data + ua->offset;
        const float *pb = (const float *)ub->storage->data + ub->offset;
        float *pc = (float *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          hey_gemm_f32_blocked(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, (float)alpha);
        }
      } else {
        const double *pa = (const double *)ua->storage->data + ua->offset;
        const double *pb = (const double *)ub->storage->data + ub->offset;
        double *pc = (double *)out->storage->data;
        for (size_t bi = 0; bi < batch; bi++) {
          hey_gemm_f64_blocked(pa + bi * M * K, transA, lda, pb + bi * K * N, transB, ldb, pc + bi * M * N, ldc, (int)M, (int)N, (int)K, alpha);
        }
      }
    }
    hey_tensor_last_backend = "cpu_c11";
  }

done:
  hey_tensor_release(ac);
  hey_tensor_release(bc);
  hey_tensor_cooperative_yield(flops);
  if (gpu_finite_status == -1) {
    hey_tensor_release(out);
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC,
                     (a->dtype == HEY_TENSOR_F16)
                       ? "tensor: float16 operation produced infinity or NaN"
                       : "tensor: float32 operation produced infinity or NaN");
    return NULL;
  }
  if (gpu_finite_status == 0 && !hey_tensor_check_finite_buffer(out)) {
    hey_tensor_release(out);
    return NULL;
  }
  return out;
}

static HeyTensor *hey_tensor_matmul_core(const HeyTensor *a, const HeyTensor *b, double alpha) {
  return hey_tensor_matmul_core_ex(a, b, alpha, 1u);
}

/* ----------------------------------------------------------------------------
 * Elementwise, Reduction, Activation, Softmax, LayerNorm & Attention Kernels
 * ---------------------------------------------------------------------------- */

static int hey_tensor_same_shape(const HeyTensor *a, const HeyTensor *b) {
  if (a->ndim != b->ndim) return 0;
  for (uint8_t d = 0; d < a->ndim; d++) if (a->shape[d] != b->shape[d]) return 0;
  return 1;
}

/* op: 0=add, 1=sub, 2=mul */
static HeyTensor *hey_tensor_binop_core(const HeyTensor *a, const HeyTensor *b, int op) {
  hey_tensor_backends_ensure();
  if (a->dtype != b->dtype) {
    hey_runtime_error("tensor elementwise op expects matching dtypes");
    return NULL;
  }
  int bias_bcast = (a->ndim >= 2 && b->ndim == 1 && a->shape[a->ndim - 1] == b->shape[0]);
  if (!hey_tensor_same_shape(a, b) && !bias_bcast) {
    hey_runtime_error("tensor elementwise op shape mismatch");
    return NULL;
  }
  uint8_t dev = (b->device_pref == HEY_TENSOR_DEV_GPU) ? HEY_TENSOR_DEV_GPU : a->device_pref;
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, dev, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;

  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, dev);
  HeyTensor *bc = b->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(b, b->dtype, dev);
  const HeyTensor *ua = ac ? ac : a;
  const HeyTensor *ub = bc ? bc : b;
  size_t n = a->numel;
  size_t last_d = bias_bcast ? (size_t)b->shape[0] : n;

  if (a->dtype == HEY_TENSOR_I64) {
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
  } else if (a->dtype == HEY_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    const float *pb = (const float *)ub->storage->data + ub->offset;
    float *pc = (float *)out->storage->data;
#if defined(__APPLE__)
    if (!bias_bcast && dev != HEY_TENSOR_DEV_SCALAR && hey_tb.vdsp_vadd_f && hey_tb.vdsp_vsub_f && hey_tb.vdsp_vmul_f) {
      if (op == 0) hey_tb.vdsp_vadd_f(pa, 1, pb, 1, pc, 1, (unsigned long)n);
      /* Note: vDSP_vsub computes C = B - A, so pass (pb, pa) for A - B! */
      else if (op == 1) hey_tb.vdsp_vsub_f(pb, 1, pa, 1, pc, 1, (unsigned long)n);
      else hey_tb.vdsp_vmul_f(pa, 1, pb, 1, pc, 1, (unsigned long)n);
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
  } else if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    const uint16_t *pb = (const uint16_t *)ub->storage->data + ub->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == HEY_TENSOR_BF16);
    for (size_t i = 0; i < n; i++) {
      float av = is_bf16 ? hey_bf16_to_f32(pa[i]) : hey_f16_to_f32(pa[i]);
      float bv = is_bf16 ? hey_bf16_to_f32(pb[bias_bcast ? (i % last_d) : i]) : hey_f16_to_f32(pb[bias_bcast ? (i % last_d) : i]);
      float r = (op == 0) ? (av + bv) : ((op == 1) ? (av - bv) : (av * bv));
      pc[i] = is_bf16 ? hey_f32_to_bf16(r) : hey_f32_to_f16(r);
    }
  } else {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    const double *pb = (const double *)ub->storage->data + ub->offset;
    double *pc = (double *)out->storage->data;
#if defined(__APPLE__)
    if (!bias_bcast && dev != HEY_TENSOR_DEV_SCALAR && hey_tb.vdsp_vadd_d && hey_tb.vdsp_vsub_d && hey_tb.vdsp_vmul_d) {
      if (op == 0) hey_tb.vdsp_vadd_d(pa, 1, pb, 1, pc, 1, (unsigned long)n);
      else if (op == 1) hey_tb.vdsp_vsub_d(pb, 1, pa, 1, pc, 1, (unsigned long)n);
      else hey_tb.vdsp_vmul_d(pa, 1, pb, 1, pc, 1, (unsigned long)n);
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

  hey_tensor_release(ac);
  hey_tensor_release(bc);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

static HeyTensor *hey_tensor_scale_core(const HeyTensor *a, double scalar) {
  hey_tensor_backends_ensure();
  if (!isfinite(scalar)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "tensor.scale: non-finite scalar");
    return NULL;
  }
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const HeyTensor *ua = ac ? ac : a;
  size_t n = a->numel;
  if (a->dtype == HEY_TENSOR_I64) {
    int64_t sc = (int64_t)scalar;
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    for (size_t i = 0; i < n; i++) pc[i] = pa[i] * sc;
  } else if (a->dtype == HEY_TENSOR_F32) {
    float sc = (float)scalar;
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
#if defined(__APPLE__)
    if (a->device_pref != HEY_TENSOR_DEV_SCALAR && hey_tb.vdsp_vsmul_f) {
      hey_tb.vdsp_vsmul_f(pa, 1, &sc, pc, 1, (unsigned long)n);
    } else
#endif
    {
      for (size_t i = 0; i < n; i++) pc[i] = pa[i] * sc;
    }
  } else if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
    float sc = (float)scalar;
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == HEY_TENSOR_BF16);
    for (size_t i = 0; i < n; i++) {
      float v = (is_bf16 ? hey_bf16_to_f32(pa[i]) : hey_f16_to_f32(pa[i])) * sc;
      pc[i] = is_bf16 ? hey_f32_to_bf16(v) : hey_f32_to_f16(v);
    }
  } else {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
#if defined(__APPLE__)
    if (a->device_pref != HEY_TENSOR_DEV_SCALAR && hey_tb.vdsp_vsmul_d) {
      hey_tb.vdsp_vsmul_d(pa, 1, &scalar, pc, 1, (unsigned long)n);
    } else
#endif
    {
      for (size_t i = 0; i < n; i++) pc[i] = pa[i] * scalar;
    }
  }
  hey_tensor_release(ac);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

static HeyTensor *hey_tensor_softmax_core(const HeyTensor *a) {
  hey_tensor_backends_ensure();
  if (a->ndim == 0 || a->dtype == HEY_TENSOR_I64) {
    hey_runtime_error("tensor.softmax expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const HeyTensor *ua = ac ? ac : a;
  size_t cols = (size_t)a->shape[a->ndim - 1];
  size_t rows = (cols > 0) ? (a->numel / cols) : 0u;

#if defined(__APPLE__)
  int want_gpu = (a->device_pref == HEY_TENSOR_DEV_GPU) ||
                 (a->device_pref == HEY_TENSOR_DEV_AUTO && a->dtype == HEY_TENSOR_F32 &&
                  hey_tb.metal_available && a->numel >= 262144u);
  if (want_gpu && hey_tb.metal_available && a->dtype == HEY_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    void *mIn = (ua->offset == 0 && ua->storage->is_metal_shared) ? ua->storage->mtl_buffer : NULL;
    void *mOut = out->storage->is_metal_shared ? out->storage->mtl_buffer : NULL;
    if (hey_metal_mps_softmax_f32(rows, cols, pa, mIn, pc, mOut)) {
      hey_tensor_last_backend = "metal_mps";
      hey_tensor_release(ac);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
      return out;
    }
    if (a->device_pref == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(ac);
      hey_tensor_release(out);
      hey_runtime_error("tensor.softmax: Metal MPS softmax failed on explicit Device.gpu()");
      return NULL;
    }
  }
#endif

  if (a->dtype == HEY_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    for (size_t r = 0; r < rows; r++) {
      const float *in_r = pa + r * cols;
      float *out_r = pc + r * cols;
      float mx = in_r[0];
      for (size_t c = 1; c < cols; c++) if (in_r[c] > mx) mx = in_r[c];
      for (size_t c = 0; c < cols; c++) out_r[c] = in_r[c] - mx;
#if defined(__APPLE__)
      if (a->device_pref != HEY_TENSOR_DEV_SCALAR && hey_tb.vvexpf_fn && cols <= (size_t)INT_MAX) {
        int n = (int)cols;
        hey_tb.vvexpf_fn(out_r, out_r, &n);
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
  } else if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == HEY_TENSOR_BF16);
    double *tmp = (double *)hey_xmalloc(cols * sizeof(double));
    for (size_t r = 0; r < rows; r++) {
      const uint16_t *in_r = pa + r * cols;
      uint16_t *out_r = pc + r * cols;
      double mx = is_bf16 ? (double)hey_bf16_to_f32(in_r[0]) : (double)hey_f16_to_f32(in_r[0]);
      for (size_t c = 1; c < cols; c++) {
        double v = is_bf16 ? (double)hey_bf16_to_f32(in_r[c]) : (double)hey_f16_to_f32(in_r[c]);
        if (v > mx) mx = v;
      }
      double sum = 0.0;
      for (size_t c = 0; c < cols; c++) {
        double v = is_bf16 ? (double)hey_bf16_to_f32(in_r[c]) : (double)hey_f16_to_f32(in_r[c]);
        tmp[c] = exp(v - mx);
        sum += tmp[c];
      }
      double inv = (sum > 0.0) ? (1.0 / sum) : 0.0;
      for (size_t c = 0; c < cols; c++) {
        float fv = (float)(tmp[c] * inv);
        out_r[c] = is_bf16 ? hey_f32_to_bf16(fv) : hey_f32_to_f16(fv);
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
      if (a->device_pref != HEY_TENSOR_DEV_SCALAR && hey_tb.vvexp_fn && cols <= (size_t)INT_MAX) {
        int n = (int)cols;
        hey_tb.vvexp_fn(out_r, out_r, &n);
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
  hey_tensor_last_backend = (a->device_pref == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : (hey_tb.accelerate_available ? "accelerate_amx" : "cpu_c11");
  hey_tensor_release(ac);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

static HeyTensor *hey_tensor_layer_norm_core(const HeyTensor *a, double eps) {
  if (a->ndim == 0 || a->dtype == HEY_TENSOR_I64) {
    hey_runtime_error("tensor.layer_norm expects a floating-point tensor of rank >= 1");
    return NULL;
  }
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return NULL;
  if (a->numel == 0) return out;
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const HeyTensor *ua = ac ? ac : a;
  size_t cols = (size_t)a->shape[a->ndim - 1];
  size_t rows = (cols > 0) ? (a->numel / cols) : 0u;

  if (a->dtype == HEY_TENSOR_F32) {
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
  } else if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == HEY_TENSOR_BF16);
    for (size_t r = 0; r < rows; r++) {
      const uint16_t *in_r = pa + r * cols;
      uint16_t *out_r = pc + r * cols;
      double mean = 0.0;
      for (size_t c = 0; c < cols; c++) mean += is_bf16 ? (double)hey_bf16_to_f32(in_r[c]) : (double)hey_f16_to_f32(in_r[c]);
      mean /= (double)cols;
      double var = 0.0;
      for (size_t c = 0; c < cols; c++) {
        double v = is_bf16 ? (double)hey_bf16_to_f32(in_r[c]) : (double)hey_f16_to_f32(in_r[c]);
        double d = v - mean;
        var += d * d;
      }
      var /= (double)cols;
      double inv_std = 1.0 / sqrt(var + eps);
      for (size_t c = 0; c < cols; c++) {
        double v = is_bf16 ? (double)hey_bf16_to_f32(in_r[c]) : (double)hey_f16_to_f32(in_r[c]);
        float fv = (float)((v - mean) * inv_std);
        out_r[c] = is_bf16 ? hey_f32_to_bf16(fv) : hey_f32_to_f16(fv);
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
  hey_tensor_release(ac);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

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
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out) return hey_llvm_box_value(hey_nil());
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const HeyTensor *ua = ac ? ac : a;
  if (a->dtype == HEY_TENSOR_F32) {
    const float *pa = (const float *)ua->storage->data + ua->offset;
    float *pc = (float *)out->storage->data;
    for (size_t i = 0; i < a->numel; i++) pc[i] = pa[i] > 0.0f ? pa[i] : 0.0f;
  } else if (a->dtype == HEY_TENSOR_F64) {
    const double *pa = (const double *)ua->storage->data + ua->offset;
    double *pc = (double *)out->storage->data;
    for (size_t i = 0; i < a->numel; i++) pc[i] = pa[i] > 0.0 ? pa[i] : 0.0;
  } else if (a->dtype == HEY_TENSOR_F16 || a->dtype == HEY_TENSOR_BF16) {
    const uint16_t *pa = (const uint16_t *)ua->storage->data + ua->offset;
    uint16_t *pc = (uint16_t *)out->storage->data;
    int is_bf16 = (a->dtype == HEY_TENSOR_BF16);
    for (size_t i = 0; i < a->numel; i++) {
      float v = is_bf16 ? hey_bf16_to_f32(pa[i]) : hey_f16_to_f32(pa[i]);
      float r = v > 0.0f ? v : 0.0f;
      pc[i] = is_bf16 ? hey_f32_to_bf16(r) : hey_f32_to_f16(r);
    }
  } else {
    const int64_t *pa = (const int64_t *)ua->storage->data + ua->offset;
    int64_t *pc = (int64_t *)out->storage->data;
    for (size_t i = 0; i < a->numel; i++) pc[i] = pa[i] > 0 ? pa[i] : 0;
  }
  hey_tensor_release(ac);
  return hey_llvm_box_value(hey_tensor_value_take(out));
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

  uint8_t dev = q->device_pref;
  if (k->device_pref == HEY_TENSOR_DEV_GPU || v->device_pref == HEY_TENSOR_DEV_GPU) dev = HEY_TENSOR_DEV_GPU;
  int64_t out_shape[3];
  if (q->ndim == 2) { out_shape[0] = (int64_t)Tq; out_shape[1] = (int64_t)Dv; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)Tq; out_shape[2] = (int64_t)Dv; }

  HeyTensor *out = hey_tensor_alloc_new(q->ndim, out_shape, q->dtype, dev, (Tq == 0 || Tk == 0 || Dv == 0));
  if (!out) return NULL;
  if (batch == 0 || Tq == 0 || Tk == 0 || D == 0 || Dv == 0) {
    hey_tensor_last_backend = "empty";
    return out;
  }

  HeyTensor *qc = q->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(q, q->dtype, dev);
  HeyTensor *kc = k->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(k, k->dtype, dev);
  HeyTensor *vc = v->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(v, v->dtype, dev);
  const HeyTensor *uq = qc ? qc : q;
  const HeyTensor *uk = kc ? kc : k;
  const HeyTensor *uv = vc ? vc : v;
  double scale = 1.0 / sqrt((double)D);
  size_t work_ops = 2u * batch * Tq * Tk * (D + Dv);

#if defined(__APPLE__)
  int gpu_dtype = (q->dtype == HEY_TENSOR_F32 || q->dtype == HEY_TENSOR_F16);
  int want_gpu = (dev == HEY_TENSOR_DEV_GPU) ||
                 (dev == HEY_TENSOR_DEV_AUTO && gpu_dtype && hey_tb.metal_available && work_ops >= 4000000u);
  if (want_gpu) {
    int ran_gpu = 0;
    if (hey_metal_shaders_ensure()) {
      if (gpu_dtype) {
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
            hey_tensor_last_backend = (q->dtype == HEY_TENSOR_F16) ? "metal_flash_attn_f16" : "metal_flash_attn";
          }
        }
        hey_mtl_release_list_drain(&rlist);
        if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
      } else if (dev == HEY_TENSOR_DEV_GPU) {
        /* Explicit GPU on f64/bf16: stage to f32 Metal FlashAttention-2 (Guardrail #1). */
        HeyTensor *qf = hey_tensor_make_contiguous_copy(uq, HEY_TENSOR_F32, HEY_TENSOR_DEV_GPU);
        HeyTensor *kf = hey_tensor_make_contiguous_copy(uk, HEY_TENSOR_F32, HEY_TENSOR_DEV_GPU);
        HeyTensor *vf = hey_tensor_make_contiguous_copy(uv, HEY_TENSOR_F32, HEY_TENSOR_DEV_GPU);
        HeyTensor *of = (qf && kf && vf) ? hey_tensor_flash_attention_core(qf, kf, vf, causal) : NULL;
        if (of) {
          for (size_t i = 0; i < out->numel; i++) {
            hey_tensor_write_elem_f64(out, i, (double)((const float *)of->storage->data)[i]);
          }
          ran_gpu = 1;
          hey_tensor_last_backend = "metal_flash_attn";
        }
        hey_tensor_release(of); hey_tensor_release(vf); hey_tensor_release(kf); hey_tensor_release(qf);
      }
    }
    if (ran_gpu) goto done;
    if (dev == HEY_TENSOR_DEV_GPU) {
      hey_tensor_release(qc); hey_tensor_release(kc); hey_tensor_release(vc); hey_tensor_release(out);
      hey_runtime_error("tensor.flash_attention: Metal GPU execution failed on explicit Device.gpu()");
      return NULL;
    }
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
  hey_tensor_last_backend = (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar_flash_attn" : "cpu_tiled_flash_attn";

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

static HeyTensor *hey_tensor_rms_norm_core(const HeyTensor *x, const HeyTensor *w, double eps) {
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
  uint8_t dev = x->device_pref;
  HeyTensor *out = hey_tensor_alloc_new(x->ndim, x->shape, x->dtype, dev, 0);
  if (!out || x->numel == 0) return out;
  HeyTensor *xc = x->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(x, x->dtype, dev);
  HeyTensor *wc = (w && !w->is_contiguous) ? hey_tensor_make_contiguous_copy(w, w->dtype, dev) : NULL;
  const HeyTensor *ux = xc ? xc : x;
  const HeyTensor *uw = wc ? wc : w;

#if defined(__APPLE__)
  int gpu_dtype = (x->dtype == HEY_TENSOR_F32 || x->dtype == HEY_TENSOR_F16);
  int want_gpu = (dev == HEY_TENSOR_DEV_GPU) ||
                 (dev == HEY_TENSOR_DEV_AUTO && gpu_dtype && hey_tb.metal_available && x->numel >= 131072u);
  if (want_gpu && gpu_dtype && hey_metal_shaders_ensure()) {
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
        hey_tensor_last_backend = (x->dtype == HEY_TENSOR_F16) ? "metal_rms_norm_f16" : "metal_rms_norm";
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
  hey_tensor_last_backend = (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
  hey_tensor_release(xc);
  hey_tensor_release(wc);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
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
  uint8_t dev = (res->device_pref == HEY_TENSOR_DEV_GPU) ? HEY_TENSOR_DEV_GPU : x->device_pref;
  HeyTensor *out = hey_tensor_alloc_new(x->ndim, x->shape, x->dtype, dev, 0);
  if (!out || x->numel == 0) return out;
  HeyTensor *xc = x->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(x, x->dtype, dev);
  HeyTensor *rc = res->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(res, res->dtype, dev);
  HeyTensor *gc = (gamma && !gamma->is_contiguous) ? hey_tensor_make_contiguous_copy(gamma, gamma->dtype, dev) : NULL;
  HeyTensor *bc = (beta && !beta->is_contiguous) ? hey_tensor_make_contiguous_copy(beta, beta->dtype, dev) : NULL;
  const HeyTensor *ux = xc ? xc : x;
  const HeyTensor *ur = rc ? rc : res;
  const HeyTensor *ug = gc ? gc : gamma;
  const HeyTensor *ub = bc ? bc : beta;

#if defined(__APPLE__)
  int gpu_dtype = (x->dtype == HEY_TENSOR_F32 || x->dtype == HEY_TENSOR_F16);
  int want_gpu = (dev == HEY_TENSOR_DEV_GPU) ||
                 (dev == HEY_TENSOR_DEV_AUTO && gpu_dtype && hey_tb.metal_available && x->numel >= 131072u);
  if (want_gpu && gpu_dtype && hey_metal_shaders_ensure()) {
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
        hey_tensor_last_backend = "metal_layer_norm_residual";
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
  hey_tensor_last_backend = (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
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

static HeyTensor *hey_tensor_silu_core(const HeyTensor *a) {
  hey_tensor_backends_ensure();
  if (!hey_tensor_is_float_dtype(a->dtype)) {
    hey_runtime_error("tensor.silu expects a floating-point tensor");
    return NULL;
  }
  HeyTensor *out = hey_tensor_alloc_new(a->ndim, a->shape, a->dtype, a->device_pref, 0);
  if (!out || a->numel == 0) return out;
  HeyTensor *ac = a->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(a, a->dtype, a->device_pref);
  const HeyTensor *ua = ac ? ac : a;
#if defined(__APPLE__)
  int gpu_dtype = (a->dtype == HEY_TENSOR_F32 || a->dtype == HEY_TENSOR_F16);
  if ((a->device_pref == HEY_TENSOR_DEV_GPU || (a->device_pref == HEY_TENSOR_DEV_AUTO && a->numel >= 131072u)) &&
      gpu_dtype && hey_metal_shaders_ensure()) {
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
        hey_tensor_last_backend = "metal_silu";
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) {
      hey_tensor_release(ac);
      if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
      return out;
    }
  }
#endif
  for (size_t i = 0; i < a->numel; i++) {
    double x = hey_tensor_read_elem_f64(ua, ua->offset + i);
    hey_tensor_write_elem_f64(out, i, x / (1.0 + exp(-x)));
  }
  hey_tensor_last_backend = (a->device_pref == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
  hey_tensor_release(ac);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
}

HeyValue *hey_llvm_tensor_silu_value(HeyValue *a_v) {
  HeyTensor *a = hey_tensor_require(a_v, "silu");
  if (!a) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_tensor_value_take(hey_tensor_silu_core(a)));
}

static HeyTensor *hey_tensor_swiglu_core(const HeyTensor *gate, const HeyTensor *up) {
  hey_tensor_backends_ensure();
  if (!hey_tensor_same_shape(gate, up) || gate->dtype != up->dtype || !hey_tensor_is_float_dtype(gate->dtype)) {
    hey_runtime_error("tensor.swiglu expects matching floating-point gate and up tensors");
    return NULL;
  }
  uint8_t dev = (up->device_pref == HEY_TENSOR_DEV_GPU) ? HEY_TENSOR_DEV_GPU : gate->device_pref;
  HeyTensor *out = hey_tensor_alloc_new(gate->ndim, gate->shape, gate->dtype, dev, 0);
  if (!out || gate->numel == 0) return out;
  HeyTensor *gc = gate->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(gate, gate->dtype, dev);
  HeyTensor *uc = up->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(up, up->dtype, dev);
  const HeyTensor *ug = gc ? gc : gate;
  const HeyTensor *uu = uc ? uc : up;

#if defined(__APPLE__)
  int gpu_dtype = (gate->dtype == HEY_TENSOR_F32 || gate->dtype == HEY_TENSOR_F16);
  int want_gpu = (dev == HEY_TENSOR_DEV_GPU) ||
                 (dev == HEY_TENSOR_DEV_AUTO && gpu_dtype && hey_tb.metal_available && gate->numel >= 131072u);
  if (want_gpu && gpu_dtype && hey_metal_shaders_ensure()) {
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
        hey_tensor_last_backend = (gate->dtype == HEY_TENSOR_F16) ? "metal_swiglu_f16" : "metal_swiglu";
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
  hey_tensor_last_backend = (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused";
  hey_tensor_release(gc);
  hey_tensor_release(uc);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return NULL; }
  return out;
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

  double bc1 = 1.0 - pow(beta1, (double)step);
  double bc2 = 1.0 - pow(beta2, (double)step);
  double inv_bc1 = (bc1 > 0.0) ? (1.0 / bc1) : 1.0;
  double inv_bc2 = (bc2 > 0.0) ? (1.0 / bc2) : 1.0;
  uint8_t dev = p->device_pref;

  HeyTensor *pc = p->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(p, p->dtype, dev);
  HeyTensor *gc = g->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(g, g->dtype, dev);
  HeyTensor *mc = m->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(m, m->dtype, dev);
  HeyTensor *vc = v->is_contiguous ? NULL : hey_tensor_make_contiguous_copy(v, v->dtype, dev);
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

  HeyTensor *p_out = cow_p ? (hey_tensor_retain(p), p) : hey_tensor_alloc_new(p->ndim, p->shape, p->dtype, dev, 0);
  HeyTensor *m_out = cow_m ? (hey_tensor_retain(m), m) : hey_tensor_alloc_new(m->ndim, m->shape, m->dtype, dev, 0);
  HeyTensor *v_out = cow_v ? (hey_tensor_retain(v), v) : hey_tensor_alloc_new(v->ndim, v->shape, v->dtype, dev, 0);
  if (!p_out || !m_out || !v_out) {
    hey_tensor_release(pc); hey_tensor_release(gc); hey_tensor_release(mc); hey_tensor_release(vc);
    hey_tensor_release(p_out); hey_tensor_release(m_out); hey_tensor_release(v_out);
    return hey_llvm_box_value(hey_nil());
  }

  int ran_gpu = 0;
#if defined(__APPLE__)
  if ((dev == HEY_TENSOR_DEV_GPU || (dev == HEY_TENSOR_DEV_AUTO && p->numel >= 131072u)) &&
      p->dtype == HEY_TENSOR_F32 && hey_metal_shaders_ensure() && hey_tb.pso_adamw_f32) {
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
        hey_tensor_last_backend = "metal_adamw";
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
    hey_tensor_last_backend = (dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar" : "cpu_fused_adamw";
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
  HeyTensor *q = hey_tensor_require(q_v, "dequantize");
  if (!q) return hey_llvm_box_value(hey_nil());
  if (!hey_tensor_is_quant_dtype(q->dtype)) {
    hey_runtime_error("tensor.dequantize expects a qint8 or qint4 tensor");
    return hey_llvm_box_value(hey_nil());
  }
  HeyTensor *out = hey_tensor_alloc_new(q->ndim, q->shape, HEY_TENSOR_F32, q->device_pref, 0);
  if (!out || q->numel == 0) return hey_llvm_box_value(hey_tensor_value_take(out));

  size_t cols = (size_t)q->shape[q->ndim - 1];
  size_t rows = (cols > 0) ? (q->numel / cols) : 0u;
  uint32_t gs = q->storage->q_group_size ? q->storage->q_group_size : 32u;
  size_t num_groups = (cols + gs - 1u) / gs;

#if defined(__APPLE__)
  if ((q->device_pref == HEY_TENSOR_DEV_GPU || (q->device_pref == HEY_TENSOR_DEV_AUTO && q->numel >= 131072u)) &&
      hey_metal_shaders_ensure()) {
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
        hey_tensor_last_backend = (q->dtype == HEY_TENSOR_QINT8) ? "metal_dequant_qint8" : "metal_dequant_qint4";
      }
    }
    hey_mtl_release_list_drain(&rlist);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);
    if (ran) return hey_llvm_box_value(hey_tensor_value_take(out));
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
  hey_tensor_last_backend = "cpu_dequant";
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

/* Fused on-the-fly dequantizing quantized GEMM/GEMV: X[M,K] (or [B,M,K]) @ Q_weight[K,N] -> Y[M,N] (f32). */
HeyValue *hey_llvm_tensor_matmul_quantized_value(HeyValue *x_v, HeyValue *qw_v) {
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

  uint8_t dev = x->device_pref;
  if (qw->device_pref == HEY_TENSOR_DEV_GPU) dev = HEY_TENSOR_DEV_GPU;
  else if (dev == HEY_TENSOR_DEV_AUTO && qw->device_pref != HEY_TENSOR_DEV_AUTO) dev = qw->device_pref;

  int64_t out_shape[3];
  if (x->ndim == 2) { out_shape[0] = (int64_t)M; out_shape[1] = (int64_t)N; }
  else { out_shape[0] = (int64_t)batch; out_shape[1] = (int64_t)M; out_shape[2] = (int64_t)N; }

  HeyTensor *out = hey_tensor_alloc_new(x->ndim, out_shape, HEY_TENSOR_F32, dev, (M == 0 || N == 0 || K == 0));
  if (!out) return hey_llvm_box_value(hey_nil());
  if (batch == 0 || M == 0 || N == 0 || K == 0) return hey_llvm_box_value(hey_tensor_value_take(out));

  HeyTensor *xf = (x->dtype == HEY_TENSOR_F32 && x->is_contiguous) ? NULL : hey_tensor_make_contiguous_copy(x, HEY_TENSOR_F32, dev);
  const HeyTensor *ux = xf ? xf : x;
  uint32_t gs = qw->storage->q_group_size ? qw->storage->q_group_size : 32u;
  size_t num_groups = (N + gs - 1u) / gs;
  size_t flops = 2u * batch * M * N * K;

#if defined(__APPLE__)
  int want_gpu = (dev == HEY_TENSOR_DEV_GPU) ||
                 (dev == HEY_TENSOR_DEV_AUTO && hey_tb.metal_available && flops >= 2000000u);
  if (want_gpu) {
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
          hey_tensor_last_backend = (qw->dtype == HEY_TENSOR_QINT8) ? "metal_matmul_qint8" : "metal_matmul_qint4";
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
  hey_tensor_last_backend = (qw->dtype == HEY_TENSOR_QINT8) ? "cpu_matmul_qint8" : "cpu_matmul_qint4";
  hey_tensor_release(xf);
  hey_tensor_cooperative_yield(flops);
  if (!hey_tensor_check_finite_buffer(out)) { hey_tensor_release(out); return hey_llvm_box_value(hey_nil()); }
  return hey_llvm_box_value(hey_tensor_value_take(out));
}

/* ----------------------------------------------------------------------------
 * 4. Lazy Graph Capture & Single-Command-Buffer Metal 4 Fused Execution
 *
 * Op codes:
 *   0=INPUT, 1=MATMUL, 2=ADD, 3=SUB, 4=MUL, 5=SCALE, 6=RELU, 7=GELU,
 *   8=SILU, 9=SWIGLU, 10=RMS_NORM, 11=LAYER_NORM, 12=SOFTMAX
 * ---------------------------------------------------------------------------- */

enum {
  HEY_GOP_INPUT      = 0,
  HEY_GOP_MATMUL     = 1,
  HEY_GOP_ADD        = 2,
  HEY_GOP_SUB        = 3,
  HEY_GOP_MUL        = 4,
  HEY_GOP_SCALE      = 5,
  HEY_GOP_RELU       = 6,
  HEY_GOP_GELU       = 7,
  HEY_GOP_SILU       = 8,
  HEY_GOP_SWIGLU     = 9,
  HEY_GOP_RMS_NORM   = 10,
  HEY_GOP_LAYER_NORM = 11,
  HEY_GOP_SOFTMAX    = 12
};

static int hey_graph_array_read_i64(HeyJsonArray *arr, size_t i, int64_t *out) {
  if (!arr || i >= arr->count) return 0;
  HeyArrayRepr r = hey_json_array_repr(arr);
  if (r == HEY_ARRAY_REPR_I64) { *out = arr->storage.i64_items[i]; return 1; }
  HeyValue v = hey_json_array_get_elem(arr, i);
  return hey_tensor_extract_i64(&v, out);
}

static int hey_graph_array_read_f64(HeyJsonArray *arr, size_t i, double *out) {
  if (!arr || i >= arr->count) return 0;
  HeyArrayRepr r = hey_json_array_repr(arr);
  if (r == HEY_ARRAY_REPR_F64) { *out = arr->storage.f64_items[i]; return 1; }
  HeyValue v = hey_json_array_get_elem(arr, i);
  return hey_tensor_extract_number_f64(&v, out);
}

HeyValue *hey_llvm_tensor_graph_eval_value(HeyValue *ops_v, HeyValue *a_ids_v, HeyValue *b_ids_v,
                                           HeyValue *scalars_v, HeyValue *inputs_v,
                                           HeyValue *out_ids_v, HeyValue *dev_v) {
  hey_tensor_ensure_ops();
  hey_tensor_backends_ensure();
  if (!ops_v || ((uintptr_t)ops_v & 1u) != 0u || ops_v->kind != HEY_ARRAY || !ops_v->as.array_value ||
      !a_ids_v || ((uintptr_t)a_ids_v & 1u) != 0u || a_ids_v->kind != HEY_ARRAY || !a_ids_v->as.array_value ||
      !b_ids_v || ((uintptr_t)b_ids_v & 1u) != 0u || b_ids_v->kind != HEY_ARRAY || !b_ids_v->as.array_value ||
      !scalars_v || ((uintptr_t)scalars_v & 1u) != 0u || scalars_v->kind != HEY_ARRAY || !scalars_v->as.array_value ||
      !inputs_v || ((uintptr_t)inputs_v & 1u) != 0u || inputs_v->kind != HEY_ARRAY || !inputs_v->as.array_value ||
      !out_ids_v || ((uintptr_t)out_ids_v & 1u) != 0u || out_ids_v->kind != HEY_ARRAY || !out_ids_v->as.array_value) {
    hey_runtime_error("tensor.graph_eval: invalid graph structure");
    return hey_llvm_box_value(hey_nil());
  }

  uint8_t dev = HEY_TENSOR_DEV_AUTO;
  if (!hey_tensor_parse_device(dev_v, &dev)) return hey_llvm_box_value(hey_nil());

  HeyJsonArray *ops_a = ops_v->as.array_value;
  HeyJsonArray *a_a = a_ids_v->as.array_value;
  HeyJsonArray *b_a = b_ids_v->as.array_value;
  HeyJsonArray *s_a = scalars_v->as.array_value;
  HeyJsonArray *in_a = inputs_v->as.array_value;
  HeyJsonArray *out_a = out_ids_v->as.array_value;
  size_t N = ops_a->count;
  if (N == 0 || a_a->count != N || b_a->count != N || s_a->count != N) {
    hey_runtime_error("tensor.graph_eval: malformed graph node tables");
    return hey_llvm_box_value(hey_nil());
  }

  int64_t *ops = (int64_t *)hey_xmalloc(N * sizeof(int64_t));
  int64_t *aid = (int64_t *)hey_xmalloc(N * sizeof(int64_t));
  int64_t *bid = (int64_t *)hey_xmalloc(N * sizeof(int64_t));
  double *sc = (double *)hey_xmalloc(N * sizeof(double));
  HeyTensor **vals = (HeyTensor **)hey_xmalloc(N * sizeof(HeyTensor *));
  memset(vals, 0, N * sizeof(HeyTensor *));

  int all_gpu_dtype = 1;
  size_t compute_ops = 0;
  uint8_t inferred_dev = dev;

  for (size_t i = 0; i < N; i++) {
    if (!hey_graph_array_read_i64(ops_a, i, &ops[i]) ||
        !hey_graph_array_read_i64(a_a, i, &aid[i]) ||
        !hey_graph_array_read_i64(b_a, i, &bid[i]) ||
        !hey_graph_array_read_f64(s_a, i, &sc[i])) {
      hey_runtime_error("tensor.graph_eval: failed reading graph node metadata");
      goto fail_cleanup;
    }
    if (ops[i] == HEY_GOP_INPUT) {
      if (aid[i] < 0 || (size_t)aid[i] >= in_a->count) {
        hey_runtime_error("tensor.graph_eval: input tensor index out of range");
        goto fail_cleanup;
      }
      HeyValue iv = hey_json_array_get_elem(in_a, (size_t)aid[i]);
      if (iv.kind != HEY_TENSOR || !iv.as.tensor_value) {
        hey_runtime_error("tensor.graph_eval: input entry is not a Tensor");
        goto fail_cleanup;
      }
      HeyTensor *t = iv.as.tensor_value;
      hey_tensor_retain(t);
      vals[i] = t;
      if (t->dtype != HEY_TENSOR_F32 && t->dtype != HEY_TENSOR_F16) all_gpu_dtype = 0;
      if (inferred_dev == HEY_TENSOR_DEV_AUTO && t->device_pref != HEY_TENSOR_DEV_AUTO) inferred_dev = t->device_pref;
    } else {
      compute_ops++;
    }
  }

  int ran_gpu_graph = 0;
#if defined(__APPLE__)
  int want_gpu = (inferred_dev == HEY_TENSOR_DEV_GPU) ||
                 (inferred_dev == HEY_TENSOR_DEV_AUTO && all_gpu_dtype &&
                  hey_tb.metal_available && compute_ops >= 2u);
  if (want_gpu && all_gpu_dtype && hey_metal_shaders_ensure()) {
    void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
    HeyMtlReleaseList rlist = {NULL, 0, 0};
    typedef void *(*ObjNoArgFn)(void *, void *);
    void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
    int gpu_ok = (cb != NULL);

    /* Keep contiguous copies of any non-contiguous inputs alive until after cb completes! */
    HeyTensor **temp_inputs = (HeyTensor **)hey_xmalloc(N * sizeof(HeyTensor *));
    memset(temp_inputs, 0, N * sizeof(HeyTensor *));

    for (size_t i = 0; i < N && gpu_ok; i++) {
      if (ops[i] == HEY_GOP_INPUT) {
        if (!vals[i]->is_contiguous || !vals[i]->storage->is_metal_shared) {
          HeyTensor *gcopy = hey_tensor_make_contiguous_copy(vals[i], vals[i]->dtype, HEY_TENSOR_DEV_GPU);
          if (!gcopy || !gcopy->storage->mtl_buffer) { hey_tensor_release(gcopy); gpu_ok = 0; break; }
          temp_inputs[i] = vals[i];
          vals[i] = gcopy;
        }
        continue;
      }
      int64_t ia = aid[i], ib = bid[i];
      if (ia < 0 || (size_t)ia >= i || !vals[ia]) { gpu_ok = 0; break; }
      const HeyTensor *ta = vals[ia];
      const HeyTensor *tb = (ib >= 0 && (size_t)ib < i) ? vals[ib] : NULL;
      int is_f16 = (ta->dtype == HEY_TENSOR_F16);

      if (ops[i] == HEY_GOP_MATMUL) {
        if (!tb || ta->ndim != tb->ndim || (ta->ndim != 2 && ta->ndim != 3) || ta->dtype != tb->dtype) { gpu_ok = 0; break; }
        size_t batch = (ta->ndim == 3) ? (size_t)ta->shape[0] : 1u;
        size_t M = (size_t)ta->shape[ta->ndim - 2];
        size_t K = (size_t)ta->shape[ta->ndim - 1];
        size_t Ndim = (size_t)tb->shape[tb->ndim - 1];
        if ((size_t)tb->shape[tb->ndim - 2] != K) { gpu_ok = 0; break; }
        int64_t os[3];
        if (ta->ndim == 2) { os[0] = (int64_t)M; os[1] = (int64_t)Ndim; }
        else { os[0] = (int64_t)batch; os[1] = (int64_t)M; os[2] = (int64_t)Ndim; }
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, os, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        if (!hey_metal_mps_gemm_ex(ta->dtype, batch, M, Ndim, K, 0, 0, 1.0,
                                   NULL, ta->storage->mtl_buffer,
                                   NULL, tb->storage->mtl_buffer,
                                   NULL, out->storage->mtl_buffer, 1u, cb, &rlist, NULL)) {
          /* Non-MPS-aligned odd dimensions: encode tiled Metal 4 compute GEMM into same cb! */
          void *pso = is_f16 ? hey_tb.pso_gemm_f16 : hey_tb.pso_gemm_f32;
          if (!pso) { gpu_ok = 0; break; }
          typedef struct { uint32_t B; uint32_t M; uint32_t N; uint32_t K; } HeyMtlGemmParams;
          HeyMtlGemmParams gp = { (uint32_t)batch, (uint32_t)M, (uint32_t)Ndim, (uint32_t)K };
          void *bufs[3] = { ta->storage->mtl_buffer, tb->storage->mtl_buffer, out->storage->mtl_buffer };
          HeyMtlSize gtg = { (Ndim + 15u) / 16u, (M + 15u) / 16u, batch };
          HeyMtlSize tgs = { 16u, 16u, 1u };
          hey_metal_encode_tg_dispatch(cb, pso, gtg, tgs, bufs, NULL, 3u, &gp, sizeof(gp), 3u);
        }
      } else if (ops[i] == HEY_GOP_ADD || ops[i] == HEY_GOP_SUB || ops[i] == HEY_GOP_MUL) {
        if (!tb || ta->dtype != tb->dtype) { gpu_ok = 0; break; }
        int bcast = (ta->ndim >= 2 && tb->ndim == 1 && ta->shape[ta->ndim - 1] == tb->shape[0]);
        if (!hey_tensor_same_shape(ta, tb) && !bcast) { gpu_ok = 0; break; }
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[3] = { ta->storage->mtl_buffer, tb->storage->mtl_buffer, out->storage->mtl_buffer };
        HeyMtlBinopParams bp = { (uint64_t)ta->numel, (uint64_t)(bcast ? (size_t)tb->shape[0] : ta->numel), (uint32_t)(ops[i] - HEY_GOP_ADD), 0u };
        hey_metal_encode_1d_dispatch(cb, is_f16 ? hey_tb.pso_binop_f16 : hey_tb.pso_binop_f32, ta->numel, bufs, NULL, 3u, &bp, sizeof(bp), 3u);
      } else if (ops[i] == HEY_GOP_SCALE) {
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[2] = { ta->storage->mtl_buffer, out->storage->mtl_buffer };
        HeyMtlScaleParams sp = { (uint64_t)ta->numel, (float)sc[i], 0u };
        hey_metal_encode_1d_dispatch(cb, is_f16 ? hey_tb.pso_scale_f16 : hey_tb.pso_scale_f32, ta->numel, bufs, NULL, 2u, &sp, sizeof(sp), 2u);
      } else if (ops[i] == HEY_GOP_RELU || ops[i] == HEY_GOP_GELU || ops[i] == HEY_GOP_SILU) {
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[2] = { ta->storage->mtl_buffer, out->storage->mtl_buffer };
        uint64_t un = (uint64_t)ta->numel;
        void *pso = NULL;
        if (ops[i] == HEY_GOP_RELU) pso = is_f16 ? hey_tb.pso_relu_f16 : hey_tb.pso_relu_f32;
        else if (ops[i] == HEY_GOP_GELU) pso = is_f16 ? hey_tb.pso_gelu_f16 : hey_tb.pso_gelu_f32;
        else pso = is_f16 ? hey_tb.pso_silu_f16 : hey_tb.pso_silu_f32;
        hey_metal_encode_1d_dispatch(cb, pso, ta->numel, bufs, NULL, 2u, &un, sizeof(un), 2u);
      } else if (ops[i] == HEY_GOP_SWIGLU) {
        if (!tb || !hey_tensor_same_shape(ta, tb) || ta->dtype != tb->dtype) { gpu_ok = 0; break; }
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[3] = { ta->storage->mtl_buffer, tb->storage->mtl_buffer, out->storage->mtl_buffer };
        uint64_t un = (uint64_t)ta->numel;
        hey_metal_encode_1d_dispatch(cb, is_f16 ? hey_tb.pso_swiglu_f16 : hey_tb.pso_swiglu_f32, ta->numel, bufs, NULL, 3u, &un, sizeof(un), 3u);
      } else if (ops[i] == HEY_GOP_RMS_NORM) {
        size_t cols = (size_t)ta->shape[ta->ndim - 1];
        size_t rows = cols ? (ta->numel / cols) : 0u;
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[3] = { ta->storage->mtl_buffer, tb ? tb->storage->mtl_buffer : ta->storage->mtl_buffer, out->storage->mtl_buffer };
        HeyMtlNormParams np = { (uint64_t)rows, (uint64_t)cols, (float)sc[i], tb ? 1u : 0u };
        HeyMtlSize gtg = { rows, 1u, 1u }, tgs = { 256u, 1u, 1u };
        hey_metal_encode_tg_dispatch(cb, is_f16 ? hey_tb.pso_rms_norm_f16 : hey_tb.pso_rms_norm_f32, gtg, tgs, bufs, NULL, 3u, &np, sizeof(np), 3u);
      } else if (ops[i] == HEY_GOP_LAYER_NORM || ops[i] == HEY_GOP_SOFTMAX) {
        size_t cols = (size_t)ta->shape[ta->ndim - 1];
        size_t rows = cols ? (ta->numel / cols) : 0u;
        HeyTensor *out = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, HEY_TENSOR_DEV_GPU, 0);
        if (!out || !out->storage->mtl_buffer) { hey_tensor_release(out); gpu_ok = 0; break; }
        vals[i] = out;
        void *bufs[2] = { ta->storage->mtl_buffer, out->storage->mtl_buffer };
        HeyMtlNormParams np = { (uint64_t)rows, (uint64_t)cols, (float)sc[i], 0u };
        HeyMtlSize gtg = { rows, 1u, 1u }, tgs = { 256u, 1u, 1u };
        void *pso = (ops[i] == HEY_GOP_LAYER_NORM)
          ? (is_f16 ? hey_tb.pso_layer_norm_f16 : hey_tb.pso_layer_norm_f32)
          : (is_f16 ? hey_tb.pso_softmax_f16 : hey_tb.pso_softmax_f32);
        hey_metal_encode_tg_dispatch(cb, pso, gtg, tgs, bufs, NULL, 2u, &np, sizeof(np), 2u);
      } else {
        gpu_ok = 0;
      }
    }

    if (gpu_ok) {
      /* ONE commit + ONE waitUntilCompleted for the ENTIRE DAG (Guardrail #2)! */
      if (hey_metal_commit_and_wait(cb)) {
        ran_gpu_graph = 1;
        hey_tensor_last_backend = "metal_graph_fused";
      }
    }
    hey_mtl_release_list_drain(&rlist);
    for (size_t i = 0; i < N; i++) {
      if (temp_inputs[i]) hey_tensor_release(temp_inputs[i]);
    }
    free(temp_inputs);
    if (hey_tb.pool_pop && pool) hey_tb.pool_pop(pool);

    if (!ran_gpu_graph) {
      /* Clean up any partial GPU outputs before either failing loudly or running CPU path. */
      for (size_t i = 0; i < N; i++) {
        if (ops[i] != HEY_GOP_INPUT && vals[i]) { hey_tensor_release(vals[i]); vals[i] = NULL; }
      }
      if (inferred_dev == HEY_TENSOR_DEV_GPU) {
        hey_runtime_error("tensor.graph_eval: Metal GPU fused graph execution failed on explicit Device.gpu()");
        goto fail_cleanup;
      }
    }
  } else if (inferred_dev == HEY_TENSOR_DEV_GPU && !all_gpu_dtype) {
    hey_runtime_error("tensor.graph_eval: explicit Device.gpu() graph requires f32 or f16 tensors");
    goto fail_cleanup;
  }
#else
  (void)all_gpu_dtype;
  if (inferred_dev == HEY_TENSOR_DEV_GPU && !hey_tensor_gpu_available()) {
    hey_runtime_error("tensor.graph_eval: explicit Device.gpu() requested but no GPU backend is available");
    goto fail_cleanup;
  }
#endif

  if (!ran_gpu_graph) {
    for (size_t i = 0; i < N; i++) {
      if (ops[i] == HEY_GOP_INPUT) continue;
      int64_t ia = aid[i], ib = bid[i];
      if (ia < 0 || (size_t)ia >= i || !vals[ia]) {
        hey_runtime_error("tensor.graph_eval: invalid node reference");
        goto fail_cleanup;
      }
      const HeyTensor *ta = vals[ia];
      const HeyTensor *tb = (ib >= 0 && (size_t)ib < i) ? vals[ib] : NULL;
      HeyTensor *res = NULL;
      switch (ops[i]) {
        case HEY_GOP_MATMUL:     res = tb ? hey_tensor_matmul_core(ta, tb, 1.0) : NULL; break;
        case HEY_GOP_ADD:        res = tb ? hey_tensor_binop_core(ta, tb, 0) : NULL; break;
        case HEY_GOP_SUB:        res = tb ? hey_tensor_binop_core(ta, tb, 1) : NULL; break;
        case HEY_GOP_MUL:        res = tb ? hey_tensor_binop_core(ta, tb, 2) : NULL; break;
        case HEY_GOP_SCALE:      res = hey_tensor_scale_core(ta, sc[i]); break;
        case HEY_GOP_RELU: {
          res = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, ta->device_pref, 0);
          if (res) {
            for (size_t k = 0; k < ta->numel; k++) {
              double v = hey_tensor_read_elem_f64(ta, hey_tensor_logical_to_storage_index(ta, k));
              hey_tensor_write_elem_f64(res, k, v > 0.0 ? v : 0.0);
            }
          }
          break;
        }
        case HEY_GOP_GELU: {
          res = hey_tensor_alloc_new(ta->ndim, ta->shape, ta->dtype, ta->device_pref, 0);
          if (res) {
            for (size_t k = 0; k < ta->numel; k++) {
              double x = hey_tensor_read_elem_f64(ta, hey_tensor_logical_to_storage_index(ta, k));
              double u = 0.7978845608028654 * (x + 0.044715 * x * x * x);
              hey_tensor_write_elem_f64(res, k, 0.5 * x * (1.0 + tanh(u)));
            }
          }
          break;
        }
        case HEY_GOP_SILU:       res = hey_tensor_silu_core(ta); break;
        case HEY_GOP_SWIGLU:     res = tb ? hey_tensor_swiglu_core(ta, tb) : NULL; break;
        case HEY_GOP_RMS_NORM:   res = hey_tensor_rms_norm_core(ta, tb, sc[i]); break;
        case HEY_GOP_LAYER_NORM: res = hey_tensor_layer_norm_core(ta, sc[i]); break;
        case HEY_GOP_SOFTMAX:    res = hey_tensor_softmax_core(ta); break;
        default: break;
      }
      if (!res) goto fail_cleanup;
      vals[i] = res;
    }
    hey_tensor_last_backend = (inferred_dev == HEY_TENSOR_DEV_SCALAR) ? "cpu_scalar_graph" : "cpu_graph_fused";
  }

  HeyJsonArray *out_arr = hey_json_array_new();
  for (size_t k = 0; k < out_a->count; k++) {
    int64_t oid = -1;
    if (!hey_graph_array_read_i64(out_a, k, &oid) || oid < 0 || (size_t)oid >= N || !vals[oid]) {
      hey_json_array_release(out_arr);
      hey_runtime_error("tensor.graph_eval: output node id out of range");
      goto fail_cleanup;
    }
    if (!hey_tensor_check_finite_buffer(vals[oid])) {
      hey_json_array_release(out_arr);
      goto fail_cleanup;
    }
    hey_tensor_retain(vals[oid]);
    hey_json_array_append_take(out_arr, hey_tensor_value_take(vals[oid]));
  }

  for (size_t i = 0; i < N; i++) hey_tensor_release(vals[i]);
  free(vals); free(ops); free(aid); free(bid); free(sc);
  hey_tensor_cooperative_yield(compute_ops * 1000000u);
  return hey_llvm_box_value(hey_json_array_value_take(out_arr));

fail_cleanup:
  for (size_t i = 0; i < N; i++) hey_tensor_release(vals[i]);
  free(vals); free(ops); free(aid); free(bid); free(sc);
  return hey_llvm_box_value(hey_nil());
}

#endif /* HEY_RT_IN_TENSOR */
