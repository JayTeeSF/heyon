// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Hey Phase 3 Compiler-Native GPU Kernel Runtime (v0.99.619a)
 *
 * Included by hey_rt_member_tensor.c (and hey_runtime_bundle.c) right after
 * pal_tensor.c so non-GPU / non-Tensor binaries never pull this object and
 * link ZERO GPU libraries (Guardrail #7).
 *
 * Capabilities:
 *   - In-process kernel registry populated by compiler-emitted
 *     @hey_gpu_kernel_register calls for every @gpu kernel fn.
 *   - Apple Silicon Metal 4 compute execution via lazy dlopen of Metal +
 *     libobjc (reusing hey_tb.mtl_device / hey_tb.mtl_queue), in-process
 *     MTLComputePipelineState caching, and zero-copy Unified Memory
 *     MTLResourceStorageModeShared buffer binding directly from HeyTensor.
 *   - Linux NVIDIA CUDA driver API execution via lazy dlopen("libcuda.so.1")
 *     (cuModuleLoadData / cuLaunchKernel) with zero link-time libcuda deps.
 *   - Guardrail #1: explicit Gpu.launch NEVER silently falls back to CPU.
 *   - L-LAN-18 finiteness enforcement on all output tensor buffers.
 * ============================================================================ */

#if HEY_RT_IN_TENSOR
#include <stdarg.h>

#define HEY_GPU_INITIAL_KERNELS 64
#define HEY_GPU_MAX_ARGS 32

typedef struct HeyGpuKernelEntry {
  const char *name;
  const char *entry_name;
  const char *sig;
  const char *msl_src;
  const char *nvptx_ir;
  const char *amdgcn_ir;
  const char *spirv_ir;
  void *mtl_pso;
} HeyGpuKernelEntry;

static HeyGpuKernelEntry *hey_gpu_kernels = NULL;
static size_t hey_gpu_kernel_count = 0;
static size_t hey_gpu_kernel_cap = 0;
static pthread_mutex_t hey_gpu_kernel_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local const char *hey_gpu_last_backend = "none";
static _Thread_local double hey_gpu_last_kernel_us = 0.0;

static void hey_gpu_errorf(const char *fmt, ...) {
  char buf[768];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  hey_runtime_error(buf);
}

static int hey_gpu_str_eq(const HeyValue *v, const char *lit) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind != HEY_STRING) return 0;
  const char *s = hey_string_value_data(v);
  size_t n = hey_string_value_length(v);
  size_t ln = strlen(lit);
  return n == ln && memcmp(s, lit, ln) == 0;
}

#if defined(__APPLE__) && !defined(_WIN32)
#ifndef HEY_MTL_SIZE_DEFINED
#define HEY_MTL_SIZE_DEFINED
typedef struct HeyMtlSize {
  size_t width;
  size_t height;
  size_t depth;
} HeyMtlSize;
#endif

typedef struct HeyGpuMetalSels {
  int ready;
  void *cls_nsstring;
  void *sel_stringWithUTF8String;
  void *sel_newLibraryWithSource;
  void *sel_newFunctionWithName;
  void *sel_newComputePipelineState;
  void *sel_computeCommandEncoder;
  void *sel_setComputePipelineState;
  void *sel_setBufferOffsetAtIndex;
  void *sel_setBytesLengthAtIndex;
  void *sel_dispatchThreadgroups;
  void *sel_endEncoding;
  void *sel_localizedDescription;
  void *sel_newBufferWithBytesOptions;
} HeyGpuMetalSels;

static HeyGpuMetalSels hey_gpu_msels;

static void hey_gpu_metal_sels_init(void) {
  if (hey_gpu_msels.ready) return;
  hey_tensor_backends_ensure();
  if (!hey_tb.metal_available || !hey_tb.objc_getClass || !hey_tb.sel_registerName) return;
  hey_gpu_msels.cls_nsstring = hey_tb.objc_getClass("NSString");
  hey_gpu_msels.sel_stringWithUTF8String = hey_tb.sel_registerName("stringWithUTF8String:");
  hey_gpu_msels.sel_newLibraryWithSource = hey_tb.sel_registerName("newLibraryWithSource:options:error:");
  hey_gpu_msels.sel_newFunctionWithName = hey_tb.sel_registerName("newFunctionWithName:");
  hey_gpu_msels.sel_newComputePipelineState = hey_tb.sel_registerName("newComputePipelineStateWithFunction:error:");
  hey_gpu_msels.sel_computeCommandEncoder = hey_tb.sel_registerName("computeCommandEncoder");
  hey_gpu_msels.sel_setComputePipelineState = hey_tb.sel_registerName("setComputePipelineState:");
  hey_gpu_msels.sel_setBufferOffsetAtIndex = hey_tb.sel_registerName("setBuffer:offset:atIndex:");
  hey_gpu_msels.sel_setBytesLengthAtIndex = hey_tb.sel_registerName("setBytes:length:atIndex:");
  hey_gpu_msels.sel_dispatchThreadgroups = hey_tb.sel_registerName("dispatchThreadgroups:threadsPerThreadgroup:");
  hey_gpu_msels.sel_endEncoding = hey_tb.sel_registerName("endEncoding");
  hey_gpu_msels.sel_localizedDescription = hey_tb.sel_registerName("localizedDescription");
  hey_gpu_msels.sel_newBufferWithBytesOptions = hey_tb.sel_registerName("newBufferWithBytes:length:options:");
  hey_gpu_msels.ready = (hey_gpu_msels.cls_nsstring != NULL);
}

static const char *hey_gpu_ns_error_cstr(void *err) {
  if (!err || !hey_tb.objc_msgSend_ptr || !hey_gpu_msels.sel_localizedDescription || !hey_tb.sel_utf8String) {
    return "unknown Metal error";
  }
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef const char *(*CstrNoArgFn)(void *, void *);
  void *desc = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(err, hey_gpu_msels.sel_localizedDescription);
  if (!desc) return "unknown Metal error";
  const char *s = ((CstrNoArgFn)hey_tb.objc_msgSend_ptr)(desc, hey_tb.sel_utf8String);
  return s ? s : "unknown Metal error";
}

static void *hey_gpu_metal_get_or_compile_pso(HeyGpuKernelEntry *entry, char *err_buf, size_t err_cap) {
  if (entry->mtl_pso) return entry->mtl_pso;
  hey_gpu_metal_sels_init();
  if (!hey_gpu_msels.ready || !hey_tb.mtl_device) {
    snprintf(err_buf, err_cap, "Metal device is not available");
    return NULL;
  }
  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  typedef void *(*StrFromCstrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  typedef void *(*NewFnFn)(void *, void *, void *);
  typedef void *(*NewPsoFn)(void *, void *, void *, void **);

  void *ns_src = ((StrFromCstrFn)hey_tb.objc_msgSend_ptr)(
      hey_gpu_msels.cls_nsstring, hey_gpu_msels.sel_stringWithUTF8String, entry->msl_src);
  void *ns_err = NULL;
  void *lib = ((NewLibFn)hey_tb.objc_msgSend_ptr)(
      hey_tb.mtl_device, hey_gpu_msels.sel_newLibraryWithSource, ns_src, NULL, &ns_err);
  if (!lib) {
    snprintf(err_buf, err_cap, "Metal MSL compilation failed for '%s': %s", entry->name, hey_gpu_ns_error_cstr(ns_err));
    if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
    return NULL;
  }
  void *ns_fn_name = ((StrFromCstrFn)hey_tb.objc_msgSend_ptr)(
      hey_gpu_msels.cls_nsstring, hey_gpu_msels.sel_stringWithUTF8String, entry->entry_name);
  void *mtl_fn = ((NewFnFn)hey_tb.objc_msgSend_ptr)(lib, hey_gpu_msels.sel_newFunctionWithName, ns_fn_name);
  if (!mtl_fn) {
    snprintf(err_buf, err_cap, "Metal kernel entry '%s' not found in compiled library", entry->entry_name);
    hey_objc_release(lib);
    if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
    return NULL;
  }
  ns_err = NULL;
  void *pso = ((NewPsoFn)hey_tb.objc_msgSend_ptr)(
      hey_tb.mtl_device, hey_gpu_msels.sel_newComputePipelineState, mtl_fn, &ns_err);
  hey_objc_release(mtl_fn);
  hey_objc_release(lib);
  if (!pso) {
    snprintf(err_buf, err_cap, "Metal compute pipeline creation failed for '%s': %s", entry->name, hey_gpu_ns_error_cstr(ns_err));
    if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
    return NULL;
  }
  entry->mtl_pso = pso;
  if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
  return pso;
}
#endif /* __APPLE__ */

#if defined(__linux__)
typedef int (*HeyCuInitFn)(unsigned int);
typedef int (*HeyCuDeviceGetFn)(int *, int);
typedef int (*HeyCuCtxCreateFn)(void **, unsigned int, int);
typedef int (*HeyCuModuleLoadDataFn)(void **, const void *);
typedef int (*HeyCuModuleGetFunctionFn)(void **, void *, const char *);
typedef int (*HeyCuMemAllocFn)(uint64_t *, size_t);
typedef int (*HeyCuMemFreeFn)(uint64_t);
typedef int (*HeyCuMemcpyHtoDFn)(uint64_t, const void *, size_t);
typedef int (*HeyCuMemcpyDtoHFn)(void *, uint64_t, size_t);
typedef int (*HeyCuLaunchKernelFn)(void *, unsigned int, unsigned int, unsigned int,
                                   unsigned int, unsigned int, unsigned int,
                                   unsigned int, void *, void **, void **);
typedef int (*HeyCuCtxSyncFn)(void);

typedef struct HeyGpuCudaDriver {
  int init_attempted;
  int available;
  void *ctx;
  HeyCuInitFn cuInit;
  HeyCuDeviceGetFn cuDeviceGet;
  HeyCuCtxCreateFn cuCtxCreate;
  HeyCuModuleLoadDataFn cuModuleLoadData;
  HeyCuModuleGetFunctionFn cuModuleGetFunction;
  HeyCuMemAllocFn cuMemAlloc;
  HeyCuMemFreeFn cuMemFree;
  HeyCuMemcpyHtoDFn cuMemcpyHtoD;
  HeyCuMemcpyDtoHFn cuMemcpyDtoH;
  HeyCuLaunchKernelFn cuLaunchKernel;
  HeyCuCtxSyncFn cuCtxSynchronize;
} HeyGpuCudaDriver;

static HeyGpuCudaDriver hey_gpu_cuda;

static int hey_gpu_cuda_driver_init(void) {
  if (hey_gpu_cuda.init_attempted) return hey_gpu_cuda.available;
  hey_gpu_cuda.init_attempted = 1;
  void *lib = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) lib = dlopen("libcuda.so", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) return 0;
  hey_gpu_cuda.cuInit = (HeyCuInitFn)dlsym(lib, "cuInit");
  hey_gpu_cuda.cuDeviceGet = (HeyCuDeviceGetFn)dlsym(lib, "cuDeviceGet");
  hey_gpu_cuda.cuCtxCreate = (HeyCuCtxCreateFn)dlsym(lib, "cuCtxCreate_v2");
  hey_gpu_cuda.cuModuleLoadData = (HeyCuModuleLoadDataFn)dlsym(lib, "cuModuleLoadData");
  hey_gpu_cuda.cuModuleGetFunction = (HeyCuModuleGetFunctionFn)dlsym(lib, "cuModuleGetFunction");
  hey_gpu_cuda.cuMemAlloc = (HeyCuMemAllocFn)dlsym(lib, "cuMemAlloc_v2");
  hey_gpu_cuda.cuMemFree = (HeyCuMemFreeFn)dlsym(lib, "cuMemFree_v2");
  hey_gpu_cuda.cuMemcpyHtoD = (HeyCuMemcpyHtoDFn)dlsym(lib, "cuMemcpyHtoD_v2");
  hey_gpu_cuda.cuMemcpyDtoH = (HeyCuMemcpyDtoHFn)dlsym(lib, "cuMemcpyDtoH_v2");
  hey_gpu_cuda.cuLaunchKernel = (HeyCuLaunchKernelFn)dlsym(lib, "cuLaunchKernel");
  hey_gpu_cuda.cuCtxSynchronize = (HeyCuCtxSyncFn)dlsym(lib, "cuCtxSynchronize");
  if (!hey_gpu_cuda.cuInit || !hey_gpu_cuda.cuDeviceGet || !hey_gpu_cuda.cuCtxCreate ||
      !hey_gpu_cuda.cuModuleLoadData || !hey_gpu_cuda.cuModuleGetFunction ||
      !hey_gpu_cuda.cuMemAlloc || !hey_gpu_cuda.cuMemFree ||
      !hey_gpu_cuda.cuMemcpyHtoD || !hey_gpu_cuda.cuMemcpyDtoH ||
      !hey_gpu_cuda.cuLaunchKernel || !hey_gpu_cuda.cuCtxSynchronize) {
    return 0;
  }
  if (hey_gpu_cuda.cuInit(0) != 0) return 0;
  int dev = 0;
  if (hey_gpu_cuda.cuDeviceGet(&dev, 0) != 0) return 0;
  if (hey_gpu_cuda.cuCtxCreate(&hey_gpu_cuda.ctx, 0, dev) != 0) return 0;
  hey_gpu_cuda.available = 1;
  return 1;
}
#endif

static double hey_gpu_now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec * 1e-3;
}

void hey_gpu_kernel_register(const char *name,
                             const char *entry_name,
                             const char *sig,
                             const char *msl,
                             const char *nvptx,
                             const char *amdgcn,
                             const char *spirv) {
  if (!name || !entry_name || !sig) return;
  pthread_mutex_lock(&hey_gpu_kernel_mutex);
  for (size_t i = 0; i < hey_gpu_kernel_count; i++) {
    if (strcmp(hey_gpu_kernels[i].name, name) == 0) {
      hey_gpu_kernels[i].entry_name = entry_name;
      hey_gpu_kernels[i].sig = sig;
      hey_gpu_kernels[i].msl_src = msl;
      hey_gpu_kernels[i].nvptx_ir = nvptx;
      hey_gpu_kernels[i].amdgcn_ir = amdgcn;
      hey_gpu_kernels[i].spirv_ir = spirv;
      pthread_mutex_unlock(&hey_gpu_kernel_mutex);
      return;
    }
  }
  if (hey_gpu_kernel_count == hey_gpu_kernel_cap) {
    size_t new_cap = hey_gpu_kernel_cap ? hey_gpu_kernel_cap * 2u : (size_t)HEY_GPU_INITIAL_KERNELS;
    if (new_cap < hey_gpu_kernel_cap || new_cap > SIZE_MAX / sizeof(HeyGpuKernelEntry)) {
      pthread_mutex_unlock(&hey_gpu_kernel_mutex);
      hey_runtime_error("Gpu kernel registry capacity overflow");
      return;
    }
    hey_gpu_kernels = (HeyGpuKernelEntry *)hey_xrealloc(hey_gpu_kernels, new_cap * sizeof(HeyGpuKernelEntry));
    hey_gpu_kernel_cap = new_cap;
  }
  HeyGpuKernelEntry *e = &hey_gpu_kernels[hey_gpu_kernel_count++];
  e->name = name;
  e->entry_name = entry_name;
  e->sig = sig;
  e->msl_src = msl;
  e->nvptx_ir = nvptx;
  e->amdgcn_ir = amdgcn;
  e->spirv_ir = spirv;
  e->mtl_pso = NULL;
  pthread_mutex_unlock(&hey_gpu_kernel_mutex);
}

void hey_gpu_kernel_host_call_error(const char *name) {
  hey_gpu_errorf("@gpu kernel fn '%s' cannot be called directly on CPU; launch it with Gpu.launch(...)",
                 name ? name : "kernel");
}

static HeyGpuKernelEntry *hey_gpu_find_kernel_locked(const char *name) {
  if (!name) return NULL;
  for (size_t i = 0; i < hey_gpu_kernel_count; i++) {
    if (strcmp(hey_gpu_kernels[i].name, name) == 0) {
      return &hey_gpu_kernels[i];
    }
  }
  return NULL;
}

static const char *hey_gpu_extract_kernel_name(HeyValue *v, char *buf, size_t cap) {
  if (!v || ((uintptr_t)v & 1u) != 0u) return NULL;
  if (v->kind == HEY_CALLABLE) {
    return hey_callable_name(*v);
  }
  if (v->kind == HEY_STRING) {
    const char *s = hey_string_value_data(v);
    size_t n = hey_string_value_length(v);
    if (!s || n == 0 || n >= cap) return NULL;
    memcpy(buf, s, n);
    buf[n] = '\0';
    return buf;
  }
  return NULL;
}

static int hey_gpu_parse_dim3(HeyValue *v, unsigned long out[3], const char *label) {
  out[0] = 1;
  out[1] = 1;
  out[2] = 1;
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind != HEY_ARRAY || !v->as.array_value) {
    hey_gpu_errorf("Gpu.launch expects %s to be a 1..3 element integer array", label);
    return 0;
  }
  HeyJsonArray *arr = v->as.array_value;
  if (arr->count < 1 || arr->count > 3) {
    hey_gpu_errorf("Gpu.launch expects %s to have 1, 2, or 3 dimensions", label);
    return 0;
  }
  for (size_t i = 0; i < arr->count; i++) {
    HeyValue elem = hey_json_array_get_elem(arr, i);
    int64_t dim = 0;
    if (elem.kind == HEY_INT) {
      dim = (int64_t)elem.as.int_value;
    } else {
      hey_gpu_errorf("Gpu.launch expects positive integer dimensions in %s", label);
      return 0;
    }
    if (dim <= 0) {
      hey_gpu_errorf("Gpu.launch %s dimension %zu must be > 0 (got %lld)", label, i, (long long)dim);
      return 0;
    }
    out[i] = (unsigned long)dim;
  }
  return 1;
}

HeyValue *hey_llvm_gpu_kernel_ir_value(HeyValue *kernel_v, HeyValue *target_v) {
  hey_tensor_ensure_ops();
  char name_buf[256];
  const char *kname = hey_gpu_extract_kernel_name(kernel_v, name_buf, sizeof(name_buf));
  if (!kname || kname[0] == '\0') {
    hey_runtime_error("Gpu.kernel_ir expects a @gpu kernel fn reference or kernel name string");
    return hey_llvm_box_value(hey_nil());
  }
  if (!target_v || ((uintptr_t)target_v & 1u) != 0u || target_v->kind != HEY_STRING) {
    hey_runtime_error("Gpu.kernel_ir expects a target string ('msl', 'nvptx64', 'amdgcn', or 'spirv64')");
    return hey_llvm_box_value(hey_nil());
  }
  pthread_mutex_lock(&hey_gpu_kernel_mutex);
  HeyGpuKernelEntry *e = hey_gpu_find_kernel_locked(kname);
  const char *src = NULL;
  if (e) {
    if (hey_gpu_str_eq(target_v, "msl") || hey_gpu_str_eq(target_v, "metal")) {
      src = e->msl_src;
    } else if (hey_gpu_str_eq(target_v, "nvptx64") || hey_gpu_str_eq(target_v, "ptx") || hey_gpu_str_eq(target_v, "cuda")) {
      src = e->nvptx_ir;
    } else if (hey_gpu_str_eq(target_v, "amdgcn") || hey_gpu_str_eq(target_v, "rocm")) {
      src = e->amdgcn_ir;
    } else if (hey_gpu_str_eq(target_v, "spirv64") || hey_gpu_str_eq(target_v, "spirv") || hey_gpu_str_eq(target_v, "vulkan")) {
      src = e->spirv_ir;
    } else if (hey_gpu_str_eq(target_v, "signature")) {
      src = e->sig;
    }
  }
  pthread_mutex_unlock(&hey_gpu_kernel_mutex);
  if (!e) {
    hey_gpu_errorf("Gpu.kernel_ir: unknown @gpu kernel fn '%s'", kname);
    return hey_llvm_box_value(hey_nil());
  }
  if (!src) {
    hey_runtime_error("Gpu.kernel_ir: unsupported target (expected 'msl', 'nvptx64', 'amdgcn', or 'spirv64')");
    return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_box_value(hey_string(src));
}

HeyValue *hey_llvm_gpu_last_backend_value(void) {
  return hey_llvm_box_value(hey_string(hey_gpu_last_backend));
}

double hey_llvm_gpu_last_kernel_us_f64(void) {
  return hey_gpu_last_kernel_us;
}

HeyValue *hey_llvm_gpu_launch_value(HeyValue *kernel_v,
                                    HeyValue *grid_v,
                                    HeyValue *block_v,
                                    HeyValue *args_v,
                                    HeyValue *device_v) {
  hey_tensor_ensure_ops();
  hey_tensor_backends_ensure();

  char name_buf[256];
  const char *kname = hey_gpu_extract_kernel_name(kernel_v, name_buf, sizeof(name_buf));
  if (!kname || kname[0] == '\0') {
    hey_runtime_error("Gpu.launch expects a @gpu kernel fn reference or kernel name string");
    return hey_llvm_box_value(hey_nil());
  }

  unsigned long grid[3], block[3];
  if (!hey_gpu_parse_dim3(grid_v, grid, "grid")) return hey_llvm_box_value(hey_nil());
  if (!hey_gpu_parse_dim3(block_v, block, "block")) return hey_llvm_box_value(hey_nil());

  if (!args_v || ((uintptr_t)args_v & 1u) != 0u || args_v->kind != HEY_ARRAY || !args_v->as.array_value) {
    hey_runtime_error("Gpu.launch expects args to be an Array");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonArray *args_arr = args_v->as.array_value;

  if (hey_gpu_str_eq(device_v, "cpu") || hey_gpu_str_eq(device_v, "scalar")) {
    hey_runtime_error("Gpu.launch requires a GPU device; silent CPU fallback is forbidden");
    return hey_llvm_box_value(hey_nil());
  }

  pthread_mutex_lock(&hey_gpu_kernel_mutex);
  HeyGpuKernelEntry *entry = hey_gpu_find_kernel_locked(kname);
  if (!entry) {
    pthread_mutex_unlock(&hey_gpu_kernel_mutex);
    hey_gpu_errorf("Gpu.launch: unknown @gpu kernel fn '%s'", kname);
    return hey_llvm_box_value(hey_nil());
  }
  size_t sig_len = strlen(entry->sig);
  if (args_arr->count != sig_len || sig_len > HEY_GPU_MAX_ARGS) {
    pthread_mutex_unlock(&hey_gpu_kernel_mutex);
    hey_gpu_errorf("Gpu.launch '%s': expected %zu arguments (sig '%s'), got %zu",
                   kname, sig_len, entry->sig, args_arr->count);
    return hey_llvm_box_value(hey_nil());
  }

#if defined(__APPLE__) && !defined(_WIN32)
  if (!hey_tb.metal_available) {
    pthread_mutex_unlock(&hey_gpu_kernel_mutex);
    hey_gpu_errorf("Gpu.launch '%s': Metal GPU is not available (no silent CPU fallback)", kname);
    return hey_llvm_box_value(hey_nil());
  }
  char err_buf[512];
  err_buf[0] = '\0';
  void *pso = hey_gpu_metal_get_or_compile_pso(entry, err_buf, sizeof(err_buf));
  const char *sig = entry->sig;
  pthread_mutex_unlock(&hey_gpu_kernel_mutex);
  if (!pso) {
    hey_runtime_error(err_buf);
    return hey_llvm_box_value(hey_nil());
  }

  HeyTensor *bound_tensors[HEY_GPU_MAX_ARGS];
  void *temp_mtl_bufs[HEY_GPU_MAX_ARGS];
  int temp_needs_writeback[HEY_GPU_MAX_ARGS];
  void *bind_mtl_bufs[HEY_GPU_MAX_ARGS];
  unsigned long bind_offsets[HEY_GPU_MAX_ARGS];
  int64_t scalar_i64[HEY_GPU_MAX_ARGS];
  float scalar_f32[HEY_GPU_MAX_ARGS];
  memset(bound_tensors, 0, sizeof(bound_tensors));
  memset(temp_mtl_bufs, 0, sizeof(temp_mtl_bufs));
  memset(temp_needs_writeback, 0, sizeof(temp_needs_writeback));
  memset(bind_mtl_bufs, 0, sizeof(bind_mtl_bufs));
  memset(bind_offsets, 0, sizeof(bind_offsets));

  void *pool = hey_tb.pool_push ? hey_tb.pool_push() : NULL;
  typedef void *(*ObjNoArgFn)(void *, void *);

  for (size_t i = 0; i < sig_len; i++) {
    HeyValue av = hey_json_array_get_elem(args_arr, i);
    char kind = sig[i];
    if (kind == 'B') {
      if (av.kind != HEY_TENSOR || !av.as.tensor_value) {
        for (size_t j = 0; j < i; j++) {
          if (temp_mtl_bufs[j]) hey_objc_release(temp_mtl_bufs[j]);
        }
        if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
        hey_gpu_errorf("Gpu.launch '%s': argument %zu must be a Tensor buffer", kname, i);
        return hey_llvm_box_value(hey_nil());
      }
      HeyTensor *t = av.as.tensor_value;
      bound_tensors[i] = t;
      if (t->dtype == HEY_TENSOR_F32 && t->is_contiguous && t->storage->is_metal_shared && t->storage->mtl_buffer) {
        /* Zero-copy Apple Silicon Unified Memory fast path! */
        bind_mtl_bufs[i] = t->storage->mtl_buffer;
        bind_offsets[i] = (unsigned long)(t->offset * sizeof(float));
      } else {
        size_t n = t->numel > 0 ? t->numel : 1;
        size_t nbytes = (n <= SIZE_MAX / sizeof(float)) ? (n * sizeof(float)) : 0u;
        void *mb = nbytes > 0u ? hey_metal_new_shared_buffer(nbytes) : NULL;
        if (!mb) {
          for (size_t j = 0; j < i; j++) {
            if (temp_mtl_bufs[j]) hey_objc_release(temp_mtl_bufs[j]);
          }
          if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
          hey_gpu_errorf("Gpu.launch '%s': failed to allocate Metal staging buffer", kname);
          return hey_llvm_box_value(hey_nil());
        }
        float *dst = (float *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(mb, hey_tb.sel_contents);
        if (t->dtype == HEY_TENSOR_F32 && t->is_contiguous) {
          memcpy(dst, (const float *)t->storage->data + t->offset, t->numel * sizeof(float));
        } else {
          for (size_t k = 0; k < t->numel; k++) {
            dst[k] = (float)hey_tensor_read_elem_f64(t, hey_tensor_logical_to_storage_index(t, k));
          }
        }
        temp_mtl_bufs[i] = mb;
        temp_needs_writeback[i] = 1;
        bind_mtl_bufs[i] = mb;
        bind_offsets[i] = 0;
      }
    } else if (kind == 'I') {
      if (av.kind == HEY_INT) {
        scalar_i64[i] = (int64_t)av.as.int_value;
      } else if (av.kind == HEY_FLOAT) {
        scalar_i64[i] = (int64_t)av.as.float_value;
      } else {
        for (size_t j = 0; j < i; j++) {
          if (temp_mtl_bufs[j]) hey_objc_release(temp_mtl_bufs[j]);
        }
        if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
        hey_gpu_errorf("Gpu.launch '%s': argument %zu must be an integer scalar", kname, i);
        return hey_llvm_box_value(hey_nil());
      }
    } else {
      double fv = 0.0;
      if (!hey_tensor_extract_number_f64(&av, &fv)) {
        for (size_t j = 0; j < i; j++) {
          if (temp_mtl_bufs[j]) hey_objc_release(temp_mtl_bufs[j]);
        }
        if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
        hey_gpu_errorf("Gpu.launch '%s': argument %zu must be a numeric scalar", kname, i);
        return hey_llvm_box_value(hey_nil());
      }
      scalar_f32[i] = (float)fv;
    }
  }

  double t0 = hey_gpu_now_us();
  void *cb = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(hey_tb.mtl_queue, hey_tb.sel_commandBuffer);
  void *enc = cb ? ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_gpu_msels.sel_computeCommandEncoder) : NULL;
  if (!cb || !enc) {
    for (size_t j = 0; j < sig_len; j++) {
      if (temp_mtl_bufs[j]) hey_objc_release(temp_mtl_bufs[j]);
    }
    if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
    hey_gpu_errorf("Gpu.launch '%s': failed to create Metal compute command encoder", kname);
    return hey_llvm_box_value(hey_nil());
  }

  typedef void (*SetPsoFn)(void *, void *, void *);
  typedef void (*SetBufFn)(void *, void *, void *, unsigned long, unsigned long);
  typedef void (*SetBytesFn)(void *, void *, const void *, unsigned long, unsigned long);
  typedef void (*DispatchFn)(void *, void *, HeyMtlSize, HeyMtlSize);
  typedef void (*VoidNoArgFn)(void *, void *);

  ((SetPsoFn)hey_tb.objc_msgSend_ptr)(enc, hey_gpu_msels.sel_setComputePipelineState, pso);
  for (size_t i = 0; i < sig_len; i++) {
    char kind = sig[i];
    if (kind == 'B') {
      ((SetBufFn)hey_tb.objc_msgSend_ptr)(
          enc, hey_gpu_msels.sel_setBufferOffsetAtIndex, bind_mtl_bufs[i], bind_offsets[i], (unsigned long)i);
    } else if (kind == 'I') {
      ((SetBytesFn)hey_tb.objc_msgSend_ptr)(
          enc, hey_gpu_msels.sel_setBytesLengthAtIndex, &scalar_i64[i], sizeof(int64_t), (unsigned long)i);
    } else {
      ((SetBytesFn)hey_tb.objc_msgSend_ptr)(
          enc, hey_gpu_msels.sel_setBytesLengthAtIndex, &scalar_f32[i], sizeof(float), (unsigned long)i);
    }
  }

  HeyMtlSize mtl_grid = {grid[0], grid[1], grid[2]};
  HeyMtlSize mtl_block = {block[0], block[1], block[2]};
  ((DispatchFn)hey_tb.objc_msgSend_ptr)(enc, hey_gpu_msels.sel_dispatchThreadgroups, mtl_grid, mtl_block);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(enc, hey_gpu_msels.sel_endEncoding);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_commit);
  ((VoidNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_waitUntilCompleted);
  double t1 = hey_gpu_now_us();

  void *cb_err = ((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(cb, hey_tb.sel_error);
  if (cb_err) {
    char cb_msg[512];
    snprintf(cb_msg, sizeof(cb_msg), "Gpu.launch '%s': Metal execution failed: %s",
             kname, hey_gpu_ns_error_cstr(cb_err));
    for (size_t j = 0; j < sig_len; j++) {
      if (temp_mtl_bufs[j]) hey_objc_release(temp_mtl_bufs[j]);
    }
    if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);
    hey_runtime_error(cb_msg);
    return hey_llvm_box_value(hey_nil());
  }

  for (size_t i = 0; i < sig_len; i++) {
    if (temp_needs_writeback[i] && temp_mtl_bufs[i] && bound_tensors[i]) {
      HeyTensor *t = bound_tensors[i];
      const float *src = (const float *)((ObjNoArgFn)hey_tb.objc_msgSend_ptr)(temp_mtl_bufs[i], hey_tb.sel_contents);
      if (t->dtype == HEY_TENSOR_F32 && t->is_contiguous) {
        memcpy((float *)t->storage->data + t->offset, src, t->numel * sizeof(float));
      } else if (t->dtype == HEY_TENSOR_F64 && t->is_contiguous) {
        double *dst = (double *)t->storage->data + t->offset;
        for (size_t k = 0; k < t->numel; k++) dst[k] = (double)src[k];
      }
      hey_objc_release(temp_mtl_bufs[i]);
      temp_mtl_bufs[i] = NULL;
    }
  }
  if (pool && hey_tb.pool_pop) hey_tb.pool_pop(pool);

  /* L-LAN-18 finiteness check across all bound tensor buffers. */
  for (size_t i = 0; i < sig_len; i++) {
    if (bound_tensors[i] && !hey_tensor_check_finite_buffer(bound_tensors[i])) {
      return hey_llvm_box_value(hey_nil());
    }
  }

  hey_gpu_last_backend = "metal4-kernel";
  hey_tensor_last_backend = "metal4-kernel";
  hey_gpu_last_kernel_us = t1 - t0;
  return hey_llvm_box_value(hey_nil());
#elif defined(__linux__)
  int has_cuda = hey_gpu_cuda_driver_init();
  const char *entry_name = entry->entry_name;
  const char *sig = entry->sig;
  const char *nvptx_src = entry->nvptx_ir;
  pthread_mutex_unlock(&hey_gpu_kernel_mutex);
  if (!has_cuda) {
    hey_gpu_errorf("Gpu.launch '%s': no CUDA GPU driver (libcuda.so.1) available (no silent CPU fallback)", kname);
    return hey_llvm_box_value(hey_nil());
  }
  void *cu_mod = NULL;
  void *cu_fn = NULL;
  if (!nvptx_src || hey_gpu_cuda.cuModuleLoadData(&cu_mod, nvptx_src) != 0 ||
      hey_gpu_cuda.cuModuleGetFunction(&cu_fn, cu_mod, entry_name) != 0) {
    hey_gpu_errorf("Gpu.launch '%s': cuModuleLoadData/cuModuleGetFunction failed", kname);
    return hey_llvm_box_value(hey_nil());
  }
  uint64_t dev_ptrs[HEY_GPU_MAX_ARGS];
  HeyTensor *bound_tensors[HEY_GPU_MAX_ARGS];
  int64_t scalar_i64[HEY_GPU_MAX_ARGS];
  float scalar_f32[HEY_GPU_MAX_ARGS];
  void *kernel_params[HEY_GPU_MAX_ARGS];
  memset(dev_ptrs, 0, sizeof(dev_ptrs));
  memset(bound_tensors, 0, sizeof(bound_tensors));
  for (size_t i = 0; i < sig_len; i++) {
    HeyValue av = hey_json_array_get_elem(args_arr, i);
    if (sig[i] == 'B') {
      if (av.kind != HEY_TENSOR || !av.as.tensor_value) {
        for (size_t j = 0; j < i; j++) if (dev_ptrs[j]) hey_gpu_cuda.cuMemFree(dev_ptrs[j]);
        hey_gpu_errorf("Gpu.launch '%s': argument %zu must be a Tensor buffer", kname, i);
        return hey_llvm_box_value(hey_nil());
      }
      HeyTensor *t = av.as.tensor_value;
      bound_tensors[i] = t;
      size_t nbytes = (t->numel > 0 ? t->numel : 1) * sizeof(float);
      if (hey_gpu_cuda.cuMemAlloc(&dev_ptrs[i], nbytes) != 0) {
        for (size_t j = 0; j < i; j++) if (dev_ptrs[j]) hey_gpu_cuda.cuMemFree(dev_ptrs[j]);
        hey_gpu_errorf("Gpu.launch '%s': cuMemAlloc failed", kname);
        return hey_llvm_box_value(hey_nil());
      }
      if (t->dtype == HEY_TENSOR_F32 && t->is_contiguous) {
        hey_gpu_cuda.cuMemcpyHtoD(dev_ptrs[i], (const float *)t->storage->data + t->offset, t->numel * sizeof(float));
      }
      kernel_params[i] = &dev_ptrs[i];
    } else if (sig[i] == 'I') {
      scalar_i64[i] = (av.kind == HEY_INT) ? (int64_t)av.as.int_value : 0;
      kernel_params[i] = &scalar_i64[i];
    } else {
      double fv = 0.0;
      hey_tensor_extract_number_f64(&av, &fv);
      scalar_f32[i] = (float)fv;
      kernel_params[i] = &scalar_f32[i];
    }
  }
  double t0 = hey_gpu_now_us();
  int lrc = hey_gpu_cuda.cuLaunchKernel(
      cu_fn, (unsigned int)grid[0], (unsigned int)grid[1], (unsigned int)grid[2],
      (unsigned int)block[0], (unsigned int)block[1], (unsigned int)block[2],
      0, NULL, kernel_params, NULL);
  int src = (lrc == 0) ? hey_gpu_cuda.cuCtxSynchronize() : lrc;
  double t1 = hey_gpu_now_us();
  for (size_t i = 0; i < sig_len; i++) {
    if (dev_ptrs[i]) {
      if (src == 0 && bound_tensors[i] && bound_tensors[i]->dtype == HEY_TENSOR_F32 && bound_tensors[i]->is_contiguous) {
        hey_gpu_cuda.cuMemcpyDtoH((float *)bound_tensors[i]->storage->data + bound_tensors[i]->offset,
                                  dev_ptrs[i], bound_tensors[i]->numel * sizeof(float));
      }
      hey_gpu_cuda.cuMemFree(dev_ptrs[i]);
    }
  }
  if (src != 0) {
    hey_gpu_errorf("Gpu.launch '%s': CUDA kernel launch failed (code %d)", kname, src);
    return hey_llvm_box_value(hey_nil());
  }
  for (size_t i = 0; i < sig_len; i++) {
    if (bound_tensors[i] && !hey_tensor_check_finite_buffer(bound_tensors[i])) {
      return hey_llvm_box_value(hey_nil());
    }
  }
  hey_gpu_last_backend = "cuda-driver-kernel";
  hey_tensor_last_backend = "cuda-driver-kernel";
  hey_gpu_last_kernel_us = t1 - t0;
  return hey_llvm_box_value(hey_nil());
#else
  pthread_mutex_unlock(&hey_gpu_kernel_mutex);
  hey_gpu_errorf("Gpu.launch '%s': GPU kernel execution is not supported on this platform", kname);
  return hey_llvm_box_value(hey_nil());
#endif
}

/* Host-side stubs for GPU kernel intrinsics (fail loudly if ever called outside @gpu kernel fn). */
int64_t hey_llvm_gpu_intrinsic_global_id(int64_t axis) {
  (void)axis;
  hey_runtime_error("gpu_global_id can only be called inside @gpu kernel fn");
  return 0;
}

int64_t hey_llvm_gpu_intrinsic_thread_id(int64_t axis) {
  (void)axis;
  hey_runtime_error("gpu_thread_id can only be called inside @gpu kernel fn");
  return 0;
}

int64_t hey_llvm_gpu_intrinsic_group_id(int64_t axis) {
  (void)axis;
  hey_runtime_error("gpu_group_id can only be called inside @gpu kernel fn");
  return 0;
}

int64_t hey_llvm_gpu_intrinsic_group_dim(int64_t axis) {
  (void)axis;
  hey_runtime_error("gpu_group_dim can only be called inside @gpu kernel fn");
  return 0;
}

int64_t hey_llvm_gpu_intrinsic_grid_dim(int64_t axis) {
  (void)axis;
  hey_runtime_error("gpu_grid_dim can only be called inside @gpu kernel fn");
  return 0;
}

HeyValue *hey_llvm_gpu_intrinsic_barrier(void) {
  hey_runtime_error("gpu_barrier can only be called inside @gpu kernel fn");
  return hey_llvm_box_value(hey_nil());
}

HeyValue *hey_llvm_gpu_intrinsic_shared_f32(int64_t count) {
  (void)count;
  hey_runtime_error("gpu_shared_f32 can only be called inside @gpu kernel fn");
  return hey_llvm_box_value(hey_nil());
}

HeyValue *hey_llvm_gpu_intrinsic_store(HeyValue *buf, int64_t idx, HeyValue *val) {
  (void)buf;
  (void)idx;
  (void)val;
  hey_runtime_error("gpu_store can only be called inside @gpu kernel fn");
  return hey_llvm_box_value(hey_nil());
}

double hey_llvm_gpu_intrinsic_exp(HeyValue *x) {
  (void)x;
  hey_runtime_error("gpu_exp can only be called inside @gpu kernel fn");
  return 0.0;
}

double hey_llvm_gpu_intrinsic_sqrt(HeyValue *x) {
  (void)x;
  hey_runtime_error("gpu_sqrt can only be called inside @gpu kernel fn");
  return 0.0;
}

double hey_llvm_gpu_intrinsic_max(HeyValue *a, HeyValue *b) {
  (void)a;
  (void)b;
  hey_runtime_error("gpu_max can only be called inside @gpu kernel fn");
  return 0.0;
}

double hey_llvm_gpu_intrinsic_min(HeyValue *a, HeyValue *b) {
  (void)a;
  (void)b;
  hey_runtime_error("gpu_min can only be called inside @gpu kernel fn");
  return 0.0;
}

double hey_llvm_gpu_intrinsic_fma(HeyValue *a, HeyValue *b, HeyValue *c) {
  (void)a;
  (void)b;
  (void)c;
  hey_runtime_error("gpu_fma can only be called inside @gpu kernel fn");
  return 0.0;
}

#endif /* HEY_RT_IN_TENSOR */
