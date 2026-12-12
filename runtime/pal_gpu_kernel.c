// SPDX-License-Identifier: Apache-2.0
/* ============================================================================
 * Hey Phase 3 Compiler-Native GPU Kernel Runtime (v0.99.619a)
 *
 * Included by jyt_rt_member_tensor.c (and jyt_runtime_bundle.c) right after
 * pal_tensor.c so non-GPU / non-Tensor binaries never pull this object and
 * link ZERO GPU libraries (Guardrail #7).
 *
 * Capabilities:
 *   - In-process kernel registry populated by compiler-emitted
 *     @jyt_gpu_kernel_register calls for every @gpu kernel fn.
 *   - Apple Silicon Metal 4 compute execution via lazy dlopen of Metal +
 *     libobjc (reusing jyt_tb.mtl_device / jyt_tb.mtl_queue), in-process
 *     MTLComputePipelineState caching, and zero-copy Unified Memory
 *     MTLResourceStorageModeShared buffer binding directly from JytTensor.
 *   - Linux NVIDIA CUDA driver API execution via lazy dlopen("libcuda.so.1")
 *     (cuModuleLoadData / cuLaunchKernel) with zero link-time libcuda deps.
 *   - Guardrail #1: explicit Gpu.launch NEVER silently falls back to CPU.
 *   - L-LAN-18 finiteness enforcement on all output tensor buffers.
 * ============================================================================ */

#if JYT_RT_IN_TENSOR
#include <stdarg.h>

#define JYT_GPU_INITIAL_KERNELS 64
#define JYT_GPU_MAX_ARGS 32

typedef struct JytGpuKernelEntry {
  const char *name;
  const char *entry_name;
  const char *sig;
  const char *msl_src;
  const char *nvptx_ir;
  const char *amdgcn_ir;
  const char *spirv_ir;
  void *mtl_pso;
} JytGpuKernelEntry;

static JytGpuKernelEntry *jyt_gpu_kernels = NULL;
static size_t jyt_gpu_kernel_count = 0;
static size_t jyt_gpu_kernel_cap = 0;
static pthread_mutex_t jyt_gpu_kernel_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local const char *jyt_gpu_last_backend = "none";
static _Thread_local double jyt_gpu_last_kernel_us = 0.0;

static void jyt_gpu_errorf(const char *fmt, ...) {
  char buf[768];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  jyt_runtime_error(buf);
}

static int jyt_gpu_str_eq(const JytValue *v, const char *lit) {
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind != JYT_STRING) return 0;
  const char *s = jyt_string_value_data(v);
  size_t n = jyt_string_value_length(v);
  size_t ln = strlen(lit);
  return n == ln && memcmp(s, lit, ln) == 0;
}

#if defined(__APPLE__) && !defined(_WIN32)
#ifndef JYT_MTL_SIZE_DEFINED
#define JYT_MTL_SIZE_DEFINED
typedef struct JytMtlSize {
  size_t width;
  size_t height;
  size_t depth;
} JytMtlSize;
#endif

typedef struct JytGpuMetalSels {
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
} JytGpuMetalSels;

static JytGpuMetalSels jyt_gpu_msels;

static void jyt_gpu_metal_sels_init(void) {
  if (jyt_gpu_msels.ready) return;
  jyt_tensor_backends_ensure();
  if (!jyt_tb.metal_available || !jyt_tb.objc_getClass || !jyt_tb.sel_registerName) return;
  jyt_gpu_msels.cls_nsstring = jyt_tb.objc_getClass("NSString");
  jyt_gpu_msels.sel_stringWithUTF8String = jyt_tb.sel_registerName("stringWithUTF8String:");
  jyt_gpu_msels.sel_newLibraryWithSource = jyt_tb.sel_registerName("newLibraryWithSource:options:error:");
  jyt_gpu_msels.sel_newFunctionWithName = jyt_tb.sel_registerName("newFunctionWithName:");
  jyt_gpu_msels.sel_newComputePipelineState = jyt_tb.sel_registerName("newComputePipelineStateWithFunction:error:");
  jyt_gpu_msels.sel_computeCommandEncoder = jyt_tb.sel_registerName("computeCommandEncoder");
  jyt_gpu_msels.sel_setComputePipelineState = jyt_tb.sel_registerName("setComputePipelineState:");
  jyt_gpu_msels.sel_setBufferOffsetAtIndex = jyt_tb.sel_registerName("setBuffer:offset:atIndex:");
  jyt_gpu_msels.sel_setBytesLengthAtIndex = jyt_tb.sel_registerName("setBytes:length:atIndex:");
  jyt_gpu_msels.sel_dispatchThreadgroups = jyt_tb.sel_registerName("dispatchThreadgroups:threadsPerThreadgroup:");
  jyt_gpu_msels.sel_endEncoding = jyt_tb.sel_registerName("endEncoding");
  jyt_gpu_msels.sel_localizedDescription = jyt_tb.sel_registerName("localizedDescription");
  jyt_gpu_msels.sel_newBufferWithBytesOptions = jyt_tb.sel_registerName("newBufferWithBytes:length:options:");
  jyt_gpu_msels.ready = (jyt_gpu_msels.cls_nsstring != NULL);
}

static const char *jyt_gpu_ns_error_cstr(void *err) {
  if (!err || !jyt_tb.objc_msgSend_ptr || !jyt_gpu_msels.sel_localizedDescription || !jyt_tb.sel_utf8String) {
    return "unknown Metal error";
  }
  typedef void *(*ObjNoArgFn)(void *, void *);
  typedef const char *(*CstrNoArgFn)(void *, void *);
  void *desc = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(err, jyt_gpu_msels.sel_localizedDescription);
  if (!desc) return "unknown Metal error";
  const char *s = ((CstrNoArgFn)jyt_tb.objc_msgSend_ptr)(desc, jyt_tb.sel_utf8String);
  return s ? s : "unknown Metal error";
}

static void *jyt_gpu_metal_get_or_compile_pso(JytGpuKernelEntry *entry, char *err_buf, size_t err_cap) {
  if (entry->mtl_pso) return entry->mtl_pso;
  jyt_gpu_metal_sels_init();
  if (!jyt_gpu_msels.ready || !jyt_tb.mtl_device) {
    snprintf(err_buf, err_cap, "Metal device is not available");
    return NULL;
  }
  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  typedef void *(*StrFromCstrFn)(void *, void *, const char *);
  typedef void *(*NewLibFn)(void *, void *, void *, void *, void **);
  typedef void *(*NewFnFn)(void *, void *, void *);
  typedef void *(*NewPsoFn)(void *, void *, void *, void **);

  void *ns_src = ((StrFromCstrFn)jyt_tb.objc_msgSend_ptr)(
      jyt_gpu_msels.cls_nsstring, jyt_gpu_msels.sel_stringWithUTF8String, entry->msl_src);
  void *ns_err = NULL;
  void *lib = ((NewLibFn)jyt_tb.objc_msgSend_ptr)(
      jyt_tb.mtl_device, jyt_gpu_msels.sel_newLibraryWithSource, ns_src, NULL, &ns_err);
  if (!lib) {
    snprintf(err_buf, err_cap, "Metal MSL compilation failed for '%s': %s", entry->name, jyt_gpu_ns_error_cstr(ns_err));
    if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
    return NULL;
  }
  void *ns_fn_name = ((StrFromCstrFn)jyt_tb.objc_msgSend_ptr)(
      jyt_gpu_msels.cls_nsstring, jyt_gpu_msels.sel_stringWithUTF8String, entry->entry_name);
  void *mtl_fn = ((NewFnFn)jyt_tb.objc_msgSend_ptr)(lib, jyt_gpu_msels.sel_newFunctionWithName, ns_fn_name);
  if (!mtl_fn) {
    snprintf(err_buf, err_cap, "Metal kernel entry '%s' not found in compiled library", entry->entry_name);
    jyt_objc_release(lib);
    if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
    return NULL;
  }
  ns_err = NULL;
  void *pso = ((NewPsoFn)jyt_tb.objc_msgSend_ptr)(
      jyt_tb.mtl_device, jyt_gpu_msels.sel_newComputePipelineState, mtl_fn, &ns_err);
  jyt_objc_release(mtl_fn);
  jyt_objc_release(lib);
  if (!pso) {
    snprintf(err_buf, err_cap, "Metal compute pipeline creation failed for '%s': %s", entry->name, jyt_gpu_ns_error_cstr(ns_err));
    if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
    return NULL;
  }
  entry->mtl_pso = pso;
  if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
  return pso;
}
#endif /* __APPLE__ */

#if defined(__linux__)
typedef int (*JytCuInitFn)(unsigned int);
typedef int (*JytCuDeviceGetFn)(int *, int);
typedef int (*JytCuCtxCreateFn)(void **, unsigned int, int);
typedef int (*JytCuModuleLoadDataFn)(void **, const void *);
typedef int (*JytCuModuleGetFunctionFn)(void **, void *, const char *);
typedef int (*JytCuMemAllocFn)(uint64_t *, size_t);
typedef int (*JytCuMemFreeFn)(uint64_t);
typedef int (*JytCuMemcpyHtoDFn)(uint64_t, const void *, size_t);
typedef int (*JytCuMemcpyDtoHFn)(void *, uint64_t, size_t);
typedef int (*JytCuLaunchKernelFn)(void *, unsigned int, unsigned int, unsigned int,
                                   unsigned int, unsigned int, unsigned int,
                                   unsigned int, void *, void **, void **);
typedef int (*JytCuCtxSyncFn)(void);

typedef struct JytGpuCudaDriver {
  int init_attempted;
  int available;
  void *ctx;
  JytCuInitFn cuInit;
  JytCuDeviceGetFn cuDeviceGet;
  JytCuCtxCreateFn cuCtxCreate;
  JytCuModuleLoadDataFn cuModuleLoadData;
  JytCuModuleGetFunctionFn cuModuleGetFunction;
  JytCuMemAllocFn cuMemAlloc;
  JytCuMemFreeFn cuMemFree;
  JytCuMemcpyHtoDFn cuMemcpyHtoD;
  JytCuMemcpyDtoHFn cuMemcpyDtoH;
  JytCuLaunchKernelFn cuLaunchKernel;
  JytCuCtxSyncFn cuCtxSynchronize;
} JytGpuCudaDriver;

static JytGpuCudaDriver jyt_gpu_cuda;

static int jyt_gpu_cuda_driver_init(void) {
  if (jyt_gpu_cuda.init_attempted) return jyt_gpu_cuda.available;
  jyt_gpu_cuda.init_attempted = 1;
  void *lib = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) lib = dlopen("libcuda.so", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) return 0;
  jyt_gpu_cuda.cuInit = (JytCuInitFn)dlsym(lib, "cuInit");
  jyt_gpu_cuda.cuDeviceGet = (JytCuDeviceGetFn)dlsym(lib, "cuDeviceGet");
  jyt_gpu_cuda.cuCtxCreate = (JytCuCtxCreateFn)dlsym(lib, "cuCtxCreate_v2");
  jyt_gpu_cuda.cuModuleLoadData = (JytCuModuleLoadDataFn)dlsym(lib, "cuModuleLoadData");
  jyt_gpu_cuda.cuModuleGetFunction = (JytCuModuleGetFunctionFn)dlsym(lib, "cuModuleGetFunction");
  jyt_gpu_cuda.cuMemAlloc = (JytCuMemAllocFn)dlsym(lib, "cuMemAlloc_v2");
  jyt_gpu_cuda.cuMemFree = (JytCuMemFreeFn)dlsym(lib, "cuMemFree_v2");
  jyt_gpu_cuda.cuMemcpyHtoD = (JytCuMemcpyHtoDFn)dlsym(lib, "cuMemcpyHtoD_v2");
  jyt_gpu_cuda.cuMemcpyDtoH = (JytCuMemcpyDtoHFn)dlsym(lib, "cuMemcpyDtoH_v2");
  jyt_gpu_cuda.cuLaunchKernel = (JytCuLaunchKernelFn)dlsym(lib, "cuLaunchKernel");
  jyt_gpu_cuda.cuCtxSynchronize = (JytCuCtxSyncFn)dlsym(lib, "cuCtxSynchronize");
  if (!jyt_gpu_cuda.cuInit || !jyt_gpu_cuda.cuDeviceGet || !jyt_gpu_cuda.cuCtxCreate ||
      !jyt_gpu_cuda.cuModuleLoadData || !jyt_gpu_cuda.cuModuleGetFunction ||
      !jyt_gpu_cuda.cuMemAlloc || !jyt_gpu_cuda.cuMemFree ||
      !jyt_gpu_cuda.cuMemcpyHtoD || !jyt_gpu_cuda.cuMemcpyDtoH ||
      !jyt_gpu_cuda.cuLaunchKernel || !jyt_gpu_cuda.cuCtxSynchronize) {
    return 0;
  }
  if (jyt_gpu_cuda.cuInit(0) != 0) return 0;
  int dev = 0;
  if (jyt_gpu_cuda.cuDeviceGet(&dev, 0) != 0) return 0;
  if (jyt_gpu_cuda.cuCtxCreate(&jyt_gpu_cuda.ctx, 0, dev) != 0) return 0;
  jyt_gpu_cuda.available = 1;
  return 1;
}
#endif

static double jyt_gpu_now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec * 1e-3;
}

void jyt_gpu_kernel_register(const char *name,
                             const char *entry_name,
                             const char *sig,
                             const char *msl,
                             const char *nvptx,
                             const char *amdgcn,
                             const char *spirv) {
  if (!name || !entry_name || !sig) return;
  pthread_mutex_lock(&jyt_gpu_kernel_mutex);
  for (size_t i = 0; i < jyt_gpu_kernel_count; i++) {
    if (strcmp(jyt_gpu_kernels[i].name, name) == 0) {
      jyt_gpu_kernels[i].entry_name = entry_name;
      jyt_gpu_kernels[i].sig = sig;
      jyt_gpu_kernels[i].msl_src = msl;
      jyt_gpu_kernels[i].nvptx_ir = nvptx;
      jyt_gpu_kernels[i].amdgcn_ir = amdgcn;
      jyt_gpu_kernels[i].spirv_ir = spirv;
      pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
      return;
    }
  }
  if (jyt_gpu_kernel_count == jyt_gpu_kernel_cap) {
    size_t new_cap = jyt_gpu_kernel_cap ? jyt_gpu_kernel_cap * 2u : (size_t)JYT_GPU_INITIAL_KERNELS;
    if (new_cap < jyt_gpu_kernel_cap || new_cap > SIZE_MAX / sizeof(JytGpuKernelEntry)) {
      pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
      jyt_runtime_error("Gpu kernel registry capacity overflow");
      return;
    }
    jyt_gpu_kernels = (JytGpuKernelEntry *)jyt_xrealloc(jyt_gpu_kernels, new_cap * sizeof(JytGpuKernelEntry));
    jyt_gpu_kernel_cap = new_cap;
  }
  JytGpuKernelEntry *e = &jyt_gpu_kernels[jyt_gpu_kernel_count++];
  e->name = name;
  e->entry_name = entry_name;
  e->sig = sig;
  e->msl_src = msl;
  e->nvptx_ir = nvptx;
  e->amdgcn_ir = amdgcn;
  e->spirv_ir = spirv;
  e->mtl_pso = NULL;
  pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
}

void jyt_gpu_kernel_host_call_error(const char *name) {
  jyt_gpu_errorf("@gpu kernel fn '%s' cannot be called directly on CPU; launch it with Gpu.launch(...)",
                 name ? name : "kernel");
}

static JytGpuKernelEntry *jyt_gpu_find_kernel_locked(const char *name) {
  if (!name) return NULL;
  for (size_t i = 0; i < jyt_gpu_kernel_count; i++) {
    if (strcmp(jyt_gpu_kernels[i].name, name) == 0) {
      return &jyt_gpu_kernels[i];
    }
  }
  return NULL;
}

static const char *jyt_gpu_extract_kernel_name(JytValue *v, char *buf, size_t cap) {
  if (!v || ((uintptr_t)v & 1u) != 0u) return NULL;
  if (v->kind == JYT_CALLABLE) {
    return jyt_callable_name(*v);
  }
  if (v->kind == JYT_STRING) {
    const char *s = jyt_string_value_data(v);
    size_t n = jyt_string_value_length(v);
    if (!s || n == 0 || n >= cap) return NULL;
    memcpy(buf, s, n);
    buf[n] = '\0';
    return buf;
  }
  return NULL;
}

static int jyt_gpu_parse_dim3(JytValue *v, unsigned long out[3], const char *label) {
  out[0] = 1;
  out[1] = 1;
  out[2] = 1;
  if (!v || ((uintptr_t)v & 1u) != 0u || v->kind != JYT_ARRAY || !v->as.array_value) {
    jyt_gpu_errorf("Gpu.launch expects %s to be a 1..3 element integer array", label);
    return 0;
  }
  JytJsonArray *arr = v->as.array_value;
  if (arr->count < 1 || arr->count > 3) {
    jyt_gpu_errorf("Gpu.launch expects %s to have 1, 2, or 3 dimensions", label);
    return 0;
  }
  for (size_t i = 0; i < arr->count; i++) {
    JytValue elem = jyt_json_array_get_elem(arr, i);
    int64_t dim = 0;
    if (elem.kind == JYT_INT) {
      dim = (int64_t)elem.as.int_value;
    } else {
      jyt_gpu_errorf("Gpu.launch expects positive integer dimensions in %s", label);
      return 0;
    }
    if (dim <= 0) {
      jyt_gpu_errorf("Gpu.launch %s dimension %zu must be > 0 (got %lld)", label, i, (long long)dim);
      return 0;
    }
    out[i] = (unsigned long)dim;
  }
  return 1;
}

JytValue *jyt_llvm_gpu_kernel_ir_value(JytValue *kernel_v, JytValue *target_v) {
  jyt_tensor_ensure_ops();
  char name_buf[256];
  const char *kname = jyt_gpu_extract_kernel_name(kernel_v, name_buf, sizeof(name_buf));
  if (!kname || kname[0] == '\0') {
    jyt_runtime_error("Gpu.kernel_ir expects a @gpu kernel fn reference or kernel name string");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (!target_v || ((uintptr_t)target_v & 1u) != 0u || target_v->kind != JYT_STRING) {
    jyt_runtime_error("Gpu.kernel_ir expects a target string ('msl', 'nvptx64', 'amdgcn', or 'spirv64')");
    return jyt_llvm_box_value(jyt_nil());
  }
  pthread_mutex_lock(&jyt_gpu_kernel_mutex);
  JytGpuKernelEntry *e = jyt_gpu_find_kernel_locked(kname);
  const char *src = NULL;
  if (e) {
    if (jyt_gpu_str_eq(target_v, "msl") || jyt_gpu_str_eq(target_v, "metal")) {
      src = e->msl_src;
    } else if (jyt_gpu_str_eq(target_v, "nvptx64") || jyt_gpu_str_eq(target_v, "ptx") || jyt_gpu_str_eq(target_v, "cuda")) {
      src = e->nvptx_ir;
    } else if (jyt_gpu_str_eq(target_v, "amdgcn") || jyt_gpu_str_eq(target_v, "rocm")) {
      src = e->amdgcn_ir;
    } else if (jyt_gpu_str_eq(target_v, "spirv64") || jyt_gpu_str_eq(target_v, "spirv") || jyt_gpu_str_eq(target_v, "vulkan")) {
      src = e->spirv_ir;
    } else if (jyt_gpu_str_eq(target_v, "signature")) {
      src = e->sig;
    }
  }
  pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
  if (!e) {
    jyt_gpu_errorf("Gpu.kernel_ir: unknown @gpu kernel fn '%s'", kname);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (!src) {
    jyt_runtime_error("Gpu.kernel_ir: unsupported target (expected 'msl', 'nvptx64', 'amdgcn', or 'spirv64')");
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(jyt_string(src));
}

JytValue *jyt_llvm_gpu_last_backend_value(void) {
  return jyt_llvm_box_value(jyt_string(jyt_gpu_last_backend));
}

double jyt_llvm_gpu_last_kernel_us_f64(void) {
  return jyt_gpu_last_kernel_us;
}

JytValue *jyt_llvm_gpu_launch_value(JytValue *kernel_v,
                                    JytValue *grid_v,
                                    JytValue *block_v,
                                    JytValue *args_v,
                                    JytValue *device_v) {
  jyt_tensor_ensure_ops();
  jyt_tensor_backends_ensure();

  char name_buf[256];
  const char *kname = jyt_gpu_extract_kernel_name(kernel_v, name_buf, sizeof(name_buf));
  if (!kname || kname[0] == '\0') {
    jyt_runtime_error("Gpu.launch expects a @gpu kernel fn reference or kernel name string");
    return jyt_llvm_box_value(jyt_nil());
  }

  unsigned long grid[3], block[3];
  if (!jyt_gpu_parse_dim3(grid_v, grid, "grid")) return jyt_llvm_box_value(jyt_nil());
  if (!jyt_gpu_parse_dim3(block_v, block, "block")) return jyt_llvm_box_value(jyt_nil());

  if (!args_v || ((uintptr_t)args_v & 1u) != 0u || args_v->kind != JYT_ARRAY || !args_v->as.array_value) {
    jyt_runtime_error("Gpu.launch expects args to be an Array");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytJsonArray *args_arr = args_v->as.array_value;

  if (jyt_gpu_str_eq(device_v, "cpu") || jyt_gpu_str_eq(device_v, "scalar")) {
    jyt_runtime_error("Gpu.launch requires a GPU device; silent CPU fallback is forbidden");
    return jyt_llvm_box_value(jyt_nil());
  }

  pthread_mutex_lock(&jyt_gpu_kernel_mutex);
  JytGpuKernelEntry *entry = jyt_gpu_find_kernel_locked(kname);
  if (!entry) {
    pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
    jyt_gpu_errorf("Gpu.launch: unknown @gpu kernel fn '%s'", kname);
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t sig_len = strlen(entry->sig);
  if (args_arr->count != sig_len || sig_len > JYT_GPU_MAX_ARGS) {
    pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
    jyt_gpu_errorf("Gpu.launch '%s': expected %zu arguments (sig '%s'), got %zu",
                   kname, sig_len, entry->sig, args_arr->count);
    return jyt_llvm_box_value(jyt_nil());
  }

#if defined(__APPLE__) && !defined(_WIN32)
  if (!jyt_tb.metal_available) {
    pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
    jyt_gpu_errorf("Gpu.launch '%s': Metal GPU is not available (no silent CPU fallback)", kname);
    return jyt_llvm_box_value(jyt_nil());
  }
  char err_buf[512];
  err_buf[0] = '\0';
  void *pso = jyt_gpu_metal_get_or_compile_pso(entry, err_buf, sizeof(err_buf));
  const char *sig = entry->sig;
  pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
  if (!pso) {
    jyt_runtime_error(err_buf);
    return jyt_llvm_box_value(jyt_nil());
  }

  JytTensor *bound_tensors[JYT_GPU_MAX_ARGS];
  void *temp_mtl_bufs[JYT_GPU_MAX_ARGS];
  int temp_needs_writeback[JYT_GPU_MAX_ARGS];
  void *bind_mtl_bufs[JYT_GPU_MAX_ARGS];
  unsigned long bind_offsets[JYT_GPU_MAX_ARGS];
  int64_t scalar_i64[JYT_GPU_MAX_ARGS];
  float scalar_f32[JYT_GPU_MAX_ARGS];
  memset(bound_tensors, 0, sizeof(bound_tensors));
  memset(temp_mtl_bufs, 0, sizeof(temp_mtl_bufs));
  memset(temp_needs_writeback, 0, sizeof(temp_needs_writeback));
  memset(bind_mtl_bufs, 0, sizeof(bind_mtl_bufs));
  memset(bind_offsets, 0, sizeof(bind_offsets));

  void *pool = jyt_tb.pool_push ? jyt_tb.pool_push() : NULL;
  typedef void *(*ObjNoArgFn)(void *, void *);

  for (size_t i = 0; i < sig_len; i++) {
    JytValue av = jyt_json_array_get_elem(args_arr, i);
    char kind = sig[i];
    if (kind == 'B') {
      if (av.kind != JYT_TENSOR || !av.as.tensor_value) {
        for (size_t j = 0; j < i; j++) {
          if (temp_mtl_bufs[j]) jyt_objc_release(temp_mtl_bufs[j]);
        }
        if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
        jyt_gpu_errorf("Gpu.launch '%s': argument %zu must be a Tensor buffer", kname, i);
        return jyt_llvm_box_value(jyt_nil());
      }
      JytTensor *t = av.as.tensor_value;
      bound_tensors[i] = t;
      if (t->dtype == JYT_TENSOR_F32 && t->is_contiguous && t->storage->is_metal_shared && t->storage->mtl_buffer) {
        /* Zero-copy Apple Silicon Unified Memory fast path! */
        bind_mtl_bufs[i] = t->storage->mtl_buffer;
        bind_offsets[i] = (unsigned long)(t->offset * sizeof(float));
      } else {
        size_t n = t->numel > 0 ? t->numel : 1;
        size_t nbytes = (n <= SIZE_MAX / sizeof(float)) ? (n * sizeof(float)) : 0u;
        void *mb = nbytes > 0u ? jyt_metal_new_shared_buffer(nbytes) : NULL;
        if (!mb) {
          for (size_t j = 0; j < i; j++) {
            if (temp_mtl_bufs[j]) jyt_objc_release(temp_mtl_bufs[j]);
          }
          if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
          jyt_gpu_errorf("Gpu.launch '%s': failed to allocate Metal staging buffer", kname);
          return jyt_llvm_box_value(jyt_nil());
        }
        float *dst = (float *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(mb, jyt_tb.sel_contents);
        if (t->dtype == JYT_TENSOR_F32 && t->is_contiguous) {
          memcpy(dst, (const float *)t->storage->data + t->offset, t->numel * sizeof(float));
        } else {
          for (size_t k = 0; k < t->numel; k++) {
            dst[k] = (float)jyt_tensor_read_elem_f64(t, jyt_tensor_logical_to_storage_index(t, k));
          }
        }
        temp_mtl_bufs[i] = mb;
        temp_needs_writeback[i] = 1;
        bind_mtl_bufs[i] = mb;
        bind_offsets[i] = 0;
      }
    } else if (kind == 'I') {
      if (av.kind == JYT_INT) {
        scalar_i64[i] = (int64_t)av.as.int_value;
      } else if (av.kind == JYT_FLOAT) {
        scalar_i64[i] = (int64_t)av.as.float_value;
      } else {
        for (size_t j = 0; j < i; j++) {
          if (temp_mtl_bufs[j]) jyt_objc_release(temp_mtl_bufs[j]);
        }
        if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
        jyt_gpu_errorf("Gpu.launch '%s': argument %zu must be an integer scalar", kname, i);
        return jyt_llvm_box_value(jyt_nil());
      }
    } else {
      double fv = 0.0;
      if (!jyt_tensor_extract_number_f64(&av, &fv)) {
        for (size_t j = 0; j < i; j++) {
          if (temp_mtl_bufs[j]) jyt_objc_release(temp_mtl_bufs[j]);
        }
        if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
        jyt_gpu_errorf("Gpu.launch '%s': argument %zu must be a numeric scalar", kname, i);
        return jyt_llvm_box_value(jyt_nil());
      }
      scalar_f32[i] = (float)fv;
    }
  }

  double t0 = jyt_gpu_now_us();
  void *cb = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(jyt_tb.mtl_queue, jyt_tb.sel_commandBuffer);
  void *enc = cb ? ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_gpu_msels.sel_computeCommandEncoder) : NULL;
  if (!cb || !enc) {
    for (size_t j = 0; j < sig_len; j++) {
      if (temp_mtl_bufs[j]) jyt_objc_release(temp_mtl_bufs[j]);
    }
    if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
    jyt_gpu_errorf("Gpu.launch '%s': failed to create Metal compute command encoder", kname);
    return jyt_llvm_box_value(jyt_nil());
  }

  typedef void (*SetPsoFn)(void *, void *, void *);
  typedef void (*SetBufFn)(void *, void *, void *, unsigned long, unsigned long);
  typedef void (*SetBytesFn)(void *, void *, const void *, unsigned long, unsigned long);
  typedef void (*DispatchFn)(void *, void *, JytMtlSize, JytMtlSize);
  typedef void (*VoidNoArgFn)(void *, void *);

  ((SetPsoFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_gpu_msels.sel_setComputePipelineState, pso);
  for (size_t i = 0; i < sig_len; i++) {
    char kind = sig[i];
    if (kind == 'B') {
      ((SetBufFn)jyt_tb.objc_msgSend_ptr)(
          enc, jyt_gpu_msels.sel_setBufferOffsetAtIndex, bind_mtl_bufs[i], bind_offsets[i], (unsigned long)i);
    } else if (kind == 'I') {
      ((SetBytesFn)jyt_tb.objc_msgSend_ptr)(
          enc, jyt_gpu_msels.sel_setBytesLengthAtIndex, &scalar_i64[i], sizeof(int64_t), (unsigned long)i);
    } else {
      ((SetBytesFn)jyt_tb.objc_msgSend_ptr)(
          enc, jyt_gpu_msels.sel_setBytesLengthAtIndex, &scalar_f32[i], sizeof(float), (unsigned long)i);
    }
  }

  JytMtlSize mtl_grid = {grid[0], grid[1], grid[2]};
  JytMtlSize mtl_block = {block[0], block[1], block[2]};
  ((DispatchFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_gpu_msels.sel_dispatchThreadgroups, mtl_grid, mtl_block);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(enc, jyt_gpu_msels.sel_endEncoding);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_commit);
  ((VoidNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_waitUntilCompleted);
  double t1 = jyt_gpu_now_us();

  void *cb_err = ((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(cb, jyt_tb.sel_error);
  if (cb_err) {
    char cb_msg[512];
    snprintf(cb_msg, sizeof(cb_msg), "Gpu.launch '%s': Metal execution failed: %s",
             kname, jyt_gpu_ns_error_cstr(cb_err));
    for (size_t j = 0; j < sig_len; j++) {
      if (temp_mtl_bufs[j]) jyt_objc_release(temp_mtl_bufs[j]);
    }
    if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);
    jyt_runtime_error(cb_msg);
    return jyt_llvm_box_value(jyt_nil());
  }

  for (size_t i = 0; i < sig_len; i++) {
    if (temp_needs_writeback[i] && temp_mtl_bufs[i] && bound_tensors[i]) {
      JytTensor *t = bound_tensors[i];
      const float *src = (const float *)((ObjNoArgFn)jyt_tb.objc_msgSend_ptr)(temp_mtl_bufs[i], jyt_tb.sel_contents);
      if (t->dtype == JYT_TENSOR_F32 && t->is_contiguous) {
        memcpy((float *)t->storage->data + t->offset, src, t->numel * sizeof(float));
      } else if (t->dtype == JYT_TENSOR_F64 && t->is_contiguous) {
        double *dst = (double *)t->storage->data + t->offset;
        for (size_t k = 0; k < t->numel; k++) dst[k] = (double)src[k];
      }
      jyt_objc_release(temp_mtl_bufs[i]);
      temp_mtl_bufs[i] = NULL;
    }
  }
  if (pool && jyt_tb.pool_pop) jyt_tb.pool_pop(pool);

  /* L-LAN-18 finiteness check across all bound tensor buffers. */
  for (size_t i = 0; i < sig_len; i++) {
    if (bound_tensors[i] && !jyt_tensor_check_finite_buffer(bound_tensors[i])) {
      return jyt_llvm_box_value(jyt_nil());
    }
  }

  jyt_gpu_last_backend = "metal4-kernel";
  jyt_tensor_last_backend = "metal4-kernel";
  jyt_gpu_last_kernel_us = t1 - t0;
  return jyt_llvm_box_value(jyt_nil());
#elif defined(__linux__)
  int has_cuda = jyt_gpu_cuda_driver_init();
  const char *entry_name = entry->entry_name;
  const char *sig = entry->sig;
  const char *nvptx_src = entry->nvptx_ir;
  pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
  if (!has_cuda) {
    jyt_gpu_errorf("Gpu.launch '%s': no CUDA GPU driver (libcuda.so.1) available (no silent CPU fallback)", kname);
    return jyt_llvm_box_value(jyt_nil());
  }
  void *cu_mod = NULL;
  void *cu_fn = NULL;
  if (!nvptx_src || jyt_gpu_cuda.cuModuleLoadData(&cu_mod, nvptx_src) != 0 ||
      jyt_gpu_cuda.cuModuleGetFunction(&cu_fn, cu_mod, entry_name) != 0) {
    jyt_gpu_errorf("Gpu.launch '%s': cuModuleLoadData/cuModuleGetFunction failed", kname);
    return jyt_llvm_box_value(jyt_nil());
  }
  uint64_t dev_ptrs[JYT_GPU_MAX_ARGS];
  JytTensor *bound_tensors[JYT_GPU_MAX_ARGS];
  int64_t scalar_i64[JYT_GPU_MAX_ARGS];
  float scalar_f32[JYT_GPU_MAX_ARGS];
  void *kernel_params[JYT_GPU_MAX_ARGS];
  memset(dev_ptrs, 0, sizeof(dev_ptrs));
  memset(bound_tensors, 0, sizeof(bound_tensors));
  for (size_t i = 0; i < sig_len; i++) {
    JytValue av = jyt_json_array_get_elem(args_arr, i);
    if (sig[i] == 'B') {
      if (av.kind != JYT_TENSOR || !av.as.tensor_value) {
        for (size_t j = 0; j < i; j++) if (dev_ptrs[j]) jyt_gpu_cuda.cuMemFree(dev_ptrs[j]);
        jyt_gpu_errorf("Gpu.launch '%s': argument %zu must be a Tensor buffer", kname, i);
        return jyt_llvm_box_value(jyt_nil());
      }
      JytTensor *t = av.as.tensor_value;
      bound_tensors[i] = t;
      size_t nbytes = (t->numel > 0 ? t->numel : 1) * sizeof(float);
      if (jyt_gpu_cuda.cuMemAlloc(&dev_ptrs[i], nbytes) != 0) {
        for (size_t j = 0; j < i; j++) if (dev_ptrs[j]) jyt_gpu_cuda.cuMemFree(dev_ptrs[j]);
        jyt_gpu_errorf("Gpu.launch '%s': cuMemAlloc failed", kname);
        return jyt_llvm_box_value(jyt_nil());
      }
      if (t->dtype == JYT_TENSOR_F32 && t->is_contiguous) {
        jyt_gpu_cuda.cuMemcpyHtoD(dev_ptrs[i], (const float *)t->storage->data + t->offset, t->numel * sizeof(float));
      }
      kernel_params[i] = &dev_ptrs[i];
    } else if (sig[i] == 'I') {
      scalar_i64[i] = (av.kind == JYT_INT) ? (int64_t)av.as.int_value : 0;
      kernel_params[i] = &scalar_i64[i];
    } else {
      double fv = 0.0;
      jyt_tensor_extract_number_f64(&av, &fv);
      scalar_f32[i] = (float)fv;
      kernel_params[i] = &scalar_f32[i];
    }
  }
  double t0 = jyt_gpu_now_us();
  int lrc = jyt_gpu_cuda.cuLaunchKernel(
      cu_fn, (unsigned int)grid[0], (unsigned int)grid[1], (unsigned int)grid[2],
      (unsigned int)block[0], (unsigned int)block[1], (unsigned int)block[2],
      0, NULL, kernel_params, NULL);
  int src = (lrc == 0) ? jyt_gpu_cuda.cuCtxSynchronize() : lrc;
  double t1 = jyt_gpu_now_us();
  for (size_t i = 0; i < sig_len; i++) {
    if (dev_ptrs[i]) {
      if (src == 0 && bound_tensors[i] && bound_tensors[i]->dtype == JYT_TENSOR_F32 && bound_tensors[i]->is_contiguous) {
        jyt_gpu_cuda.cuMemcpyDtoH((float *)bound_tensors[i]->storage->data + bound_tensors[i]->offset,
                                  dev_ptrs[i], bound_tensors[i]->numel * sizeof(float));
      }
      jyt_gpu_cuda.cuMemFree(dev_ptrs[i]);
    }
  }
  if (src != 0) {
    jyt_gpu_errorf("Gpu.launch '%s': CUDA kernel launch failed (code %d)", kname, src);
    return jyt_llvm_box_value(jyt_nil());
  }
  for (size_t i = 0; i < sig_len; i++) {
    if (bound_tensors[i] && !jyt_tensor_check_finite_buffer(bound_tensors[i])) {
      return jyt_llvm_box_value(jyt_nil());
    }
  }
  jyt_gpu_last_backend = "cuda-driver-kernel";
  jyt_tensor_last_backend = "cuda-driver-kernel";
  jyt_gpu_last_kernel_us = t1 - t0;
  return jyt_llvm_box_value(jyt_nil());
#else
  pthread_mutex_unlock(&jyt_gpu_kernel_mutex);
  jyt_gpu_errorf("Gpu.launch '%s': GPU kernel execution is not supported on this platform", kname);
  return jyt_llvm_box_value(jyt_nil());
#endif
}

/* Host-side stubs for GPU kernel intrinsics (fail loudly if ever called outside @gpu kernel fn). */
int64_t jyt_llvm_gpu_intrinsic_global_id(int64_t axis) {
  (void)axis;
  jyt_runtime_error("gpu_global_id can only be called inside @gpu kernel fn");
  return 0;
}

int64_t jyt_llvm_gpu_intrinsic_thread_id(int64_t axis) {
  (void)axis;
  jyt_runtime_error("gpu_thread_id can only be called inside @gpu kernel fn");
  return 0;
}

int64_t jyt_llvm_gpu_intrinsic_group_id(int64_t axis) {
  (void)axis;
  jyt_runtime_error("gpu_group_id can only be called inside @gpu kernel fn");
  return 0;
}

int64_t jyt_llvm_gpu_intrinsic_group_dim(int64_t axis) {
  (void)axis;
  jyt_runtime_error("gpu_group_dim can only be called inside @gpu kernel fn");
  return 0;
}

int64_t jyt_llvm_gpu_intrinsic_grid_dim(int64_t axis) {
  (void)axis;
  jyt_runtime_error("gpu_grid_dim can only be called inside @gpu kernel fn");
  return 0;
}

JytValue *jyt_llvm_gpu_intrinsic_barrier(void) {
  jyt_runtime_error("gpu_barrier can only be called inside @gpu kernel fn");
  return jyt_llvm_box_value(jyt_nil());
}

JytValue *jyt_llvm_gpu_intrinsic_shared_f32(int64_t count) {
  (void)count;
  jyt_runtime_error("gpu_shared_f32 can only be called inside @gpu kernel fn");
  return jyt_llvm_box_value(jyt_nil());
}

JytValue *jyt_llvm_gpu_intrinsic_store(JytValue *buf, int64_t idx, JytValue *val) {
  (void)buf;
  (void)idx;
  (void)val;
  jyt_runtime_error("gpu_store can only be called inside @gpu kernel fn");
  return jyt_llvm_box_value(jyt_nil());
}

double jyt_llvm_gpu_intrinsic_exp(JytValue *x) {
  (void)x;
  jyt_runtime_error("gpu_exp can only be called inside @gpu kernel fn");
  return 0.0;
}

double jyt_llvm_gpu_intrinsic_sqrt(JytValue *x) {
  (void)x;
  jyt_runtime_error("gpu_sqrt can only be called inside @gpu kernel fn");
  return 0.0;
}

double jyt_llvm_gpu_intrinsic_max(JytValue *a, JytValue *b) {
  (void)a;
  (void)b;
  jyt_runtime_error("gpu_max can only be called inside @gpu kernel fn");
  return 0.0;
}

double jyt_llvm_gpu_intrinsic_min(JytValue *a, JytValue *b) {
  (void)a;
  (void)b;
  jyt_runtime_error("gpu_min can only be called inside @gpu kernel fn");
  return 0.0;
}

double jyt_llvm_gpu_intrinsic_fma(JytValue *a, JytValue *b, JytValue *c) {
  (void)a;
  (void)b;
  (void)c;
  jyt_runtime_error("gpu_fma can only be called inside @gpu kernel fn");
  return 0.0;
}

#endif /* JYT_RT_IN_TENSOR */
