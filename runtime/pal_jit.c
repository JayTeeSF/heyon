// SPDX-License-Identifier: Apache-2.0
/*
 * In-process LLVM ORC LLJIT PAL shim for the Hey REPL session host (`build/jyt-repl`).
 *
 * Linked ONLY into `build/jyt-repl` when host LLVM C-API / libLLVM is available.
 * Never linked into ordinary Hey user binaries.
 *
 * Compiles JytMirLlvm session-entry LLVM IR text directly in memory at -O0
 * (LLVMCodeGenLevelNone) into an isolated per-entry JITDylib, resolves runtime
 * symbols directly against the host process via DynamicLibrarySearchGeneratorForProcess,
 * and returns the materialized JytNativeExtensionV1 descriptor pointer.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jyt_runtime.h"

#include <llvm/Config/llvm-config.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Orc.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

static pthread_mutex_t g_pal_jit_mutex = PTHREAD_MUTEX_INITIALIZER;
static LLVMOrcLLJITRef g_pal_jit = NULL;
static int g_pal_jit_init_failed = 0;
static char g_pal_jit_init_error[512] = {0};
static uint64_t g_pal_jit_module_seq = 0;

static void pal_jit_set_error(char *buf, size_t buf_len, const char *prefix, const char *detail) {
  if (!buf || buf_len == 0) return;
  if (prefix && detail && detail[0]) {
    snprintf(buf, buf_len, "%s: %s", prefix, detail);
  } else if (prefix) {
    snprintf(buf, buf_len, "%s", prefix);
  } else if (detail) {
    snprintf(buf, buf_len, "%s", detail);
  } else {
    buf[0] = '\0';
  }
}

static void pal_jit_consume_llvm_error(LLVMErrorRef err, char *buf, size_t buf_len, const char *prefix) {
  if (!err) return;
  char *msg = LLVMGetErrorMessage(err);
  pal_jit_set_error(buf, buf_len, prefix, msg ? msg : "unknown LLVM error");
  if (msg) LLVMDisposeErrorMessage(msg);
}

static int pal_jit_ensure_initialized_locked(char *error_buf, size_t error_len) {
  if (g_pal_jit != NULL) return 1;
  if (g_pal_jit_init_failed) {
    pal_jit_set_error(error_buf, error_len, "LLVM ORC LLJIT init failed", g_pal_jit_init_error);
    return 0;
  }

  LLVMInitializeNativeTarget();
  LLVMInitializeNativeAsmPrinter();
  LLVMInitializeNativeAsmParser();

  char *triple = LLVMGetDefaultTargetTriple();
  char *cpu = LLVMGetHostCPUName();
  char *features = LLVMGetHostCPUFeatures();

  LLVMTargetRef target = NULL;
  char *target_err = NULL;
  if (LLVMGetTargetFromTriple(triple, &target, &target_err) != 0) {
    pal_jit_set_error(g_pal_jit_init_error, sizeof(g_pal_jit_init_error), "LLVMGetTargetFromTriple", target_err);
    if (target_err) LLVMDisposeMessage(target_err);
    LLVMDisposeMessage(triple);
    LLVMDisposeMessage(cpu);
    LLVMDisposeMessage(features);
    g_pal_jit_init_failed = 1;
    pal_jit_set_error(error_buf, error_len, "LLVM ORC LLJIT init failed", g_pal_jit_init_error);
    return 0;
  }

  LLVMTargetMachineRef tm = LLVMCreateTargetMachine(
    target,
    triple,
    cpu,
    features,
    LLVMCodeGenLevelNone,
    LLVMRelocDefault,
    LLVMCodeModelJITDefault
  );
  LLVMDisposeMessage(triple);
  LLVMDisposeMessage(cpu);
  LLVMDisposeMessage(features);

  if (!tm) {
    pal_jit_set_error(g_pal_jit_init_error, sizeof(g_pal_jit_init_error), "LLVMCreateTargetMachine returned NULL", NULL);
    g_pal_jit_init_failed = 1;
    pal_jit_set_error(error_buf, error_len, "LLVM ORC LLJIT init failed", g_pal_jit_init_error);
    return 0;
  }

  /* Takes ownership of `tm` and disposes it internally. */
  LLVMOrcJITTargetMachineBuilderRef jtmb = LLVMOrcJITTargetMachineBuilderCreateFromTargetMachine(tm);
  LLVMOrcLLJITBuilderRef builder = LLVMOrcCreateLLJITBuilder();
  LLVMOrcLLJITBuilderSetJITTargetMachineBuilder(builder, jtmb);

  LLVMErrorRef err = LLVMOrcCreateLLJIT(&g_pal_jit, builder);
  if (err != LLVMErrorSuccess) {
    pal_jit_consume_llvm_error(err, g_pal_jit_init_error, sizeof(g_pal_jit_init_error), "LLVMOrcCreateLLJIT");
    g_pal_jit = NULL;
    g_pal_jit_init_failed = 1;
    pal_jit_set_error(error_buf, error_len, "LLVM ORC LLJIT init failed", g_pal_jit_init_error);
    return 0;
  }

  /* Attach host process symbol resolution to the main JITDylib. */
  LLVMOrcJITDylibRef main_jd = LLVMOrcLLJITGetMainJITDylib(g_pal_jit);
  char global_prefix = LLVMOrcLLJITGetGlobalPrefix(g_pal_jit);
  LLVMOrcDefinitionGeneratorRef proc_gen = NULL;
  err = LLVMOrcCreateDynamicLibrarySearchGeneratorForProcess(&proc_gen, global_prefix, NULL, NULL);
  if (err != LLVMErrorSuccess) {
    pal_jit_consume_llvm_error(err, g_pal_jit_init_error, sizeof(g_pal_jit_init_error), "DynamicLibrarySearchGeneratorForProcess");
    LLVMOrcDisposeLLJIT(g_pal_jit);
    g_pal_jit = NULL;
    g_pal_jit_init_failed = 1;
    pal_jit_set_error(error_buf, error_len, "LLVM ORC LLJIT init failed", g_pal_jit_init_error);
    return 0;
  }
  LLVMOrcJITDylibAddGenerator(main_jd, proc_gen);
  return 1;
}

typedef struct PalJitLookupState {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int done;
  int ok;
  LLVMOrcExecutorAddress addr;
  char error[512];
} PalJitLookupState;

static void pal_jit_lookup_callback(
  LLVMErrorRef err,
  LLVMOrcCSymbolMapPairs result,
  size_t num_pairs,
  void *ctx
) {
  PalJitLookupState *st = (PalJitLookupState *)ctx;
  pthread_mutex_lock(&st->mu);
  if (err != LLVMErrorSuccess) {
    pal_jit_consume_llvm_error(err, st->error, sizeof(st->error), "ORC lookup");
    st->ok = 0;
    st->addr = 0;
  } else if (num_pairs > 0 && result != NULL) {
    st->addr = result[0].Sym.Address;
    st->ok = (st->addr != 0);
    if (!st->ok) {
      pal_jit_set_error(st->error, sizeof(st->error), "ORC lookup returned null symbol address", NULL);
    }
  } else {
    st->ok = 0;
    st->addr = 0;
    pal_jit_set_error(st->error, sizeof(st->error), "ORC lookup returned no symbols", NULL);
  }
  st->done = 1;
  pthread_cond_signal(&st->cv);
  pthread_mutex_unlock(&st->mu);
}

static const void *jyt_pal_jit_compile_ir(
  const char *ir_text,
  size_t ir_len,
  const char *descriptor_symbol,
  char *error_buf,
  size_t error_len
) {
  if (!ir_text || ir_len == 0 || !descriptor_symbol || !descriptor_symbol[0]) {
    pal_jit_set_error(error_buf, error_len, "invalid JIT IR or descriptor symbol", NULL);
    return NULL;
  }

  pthread_mutex_lock(&g_pal_jit_mutex);

  if (!pal_jit_ensure_initialized_locked(error_buf, error_len)) {
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }

  uint64_t seq = ++g_pal_jit_module_seq;
  char mod_name[64];
  char jd_name[64];
  snprintf(mod_name, sizeof(mod_name), "jyt_repl_entry_%llu.ll", (unsigned long long)seq);
  snprintf(jd_name, sizeof(jd_name), "jyt_repl_jd_%llu", (unsigned long long)seq);

  /* Parse textual LLVM IR directly in memory into a ThreadSafeContext/Module. */
#if defined(LLVM_VERSION_MAJOR) && LLVM_VERSION_MAJOR < 19
  LLVMOrcThreadSafeContextRef ts_ctx = LLVMOrcCreateNewThreadSafeContext();
  if (!ts_ctx) {
    pthread_mutex_unlock(&g_pal_jit_mutex);
    pal_jit_set_error(error_buf, error_len, "LLVMOrcCreateNewThreadSafeContext failed", NULL);
    return NULL;
  }
  LLVMContextRef llvm_ctx = LLVMOrcThreadSafeContextGetContext(ts_ctx);
  if (!llvm_ctx) {
    LLVMOrcDisposeThreadSafeContext(ts_ctx);
    pthread_mutex_unlock(&g_pal_jit_mutex);
    pal_jit_set_error(error_buf, error_len, "LLVMOrcThreadSafeContextGetContext failed", NULL);
    return NULL;
  }

  LLVMMemoryBufferRef mem_buf = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir_text, ir_len, mod_name);
  LLVMModuleRef mod = NULL;
  char *parse_err = NULL;
  /* LLVMParseIRInContext takes ownership of mem_buf. */
  if (LLVMParseIRInContext(llvm_ctx, mem_buf, &mod, &parse_err) != 0) {
    pal_jit_set_error(error_buf, error_len, "LLVMParseIRInContext", parse_err);
    if (parse_err) LLVMDisposeMessage(parse_err);
    LLVMOrcDisposeThreadSafeContext(ts_ctx);
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }
#else
  LLVMContextRef llvm_ctx = LLVMContextCreate();
  if (!llvm_ctx) {
    pthread_mutex_unlock(&g_pal_jit_mutex);
    pal_jit_set_error(error_buf, error_len, "LLVMContextCreate failed", NULL);
    return NULL;
  }

  LLVMMemoryBufferRef mem_buf = LLVMCreateMemoryBufferWithMemoryRangeCopy(ir_text, ir_len, mod_name);
  LLVMModuleRef mod = NULL;
  char *parse_err = NULL;
  /* LLVMParseIRInContext takes ownership of mem_buf. */
  if (LLVMParseIRInContext(llvm_ctx, mem_buf, &mod, &parse_err) != 0) {
    pal_jit_set_error(error_buf, error_len, "LLVMParseIRInContext", parse_err);
    if (parse_err) LLVMDisposeMessage(parse_err);
    LLVMContextDispose(llvm_ctx);
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }

  LLVMOrcThreadSafeContextRef ts_ctx = LLVMOrcCreateNewThreadSafeContextFromLLVMContext(llvm_ctx);
  if (!ts_ctx) {
    LLVMDisposeModule(mod);
    LLVMContextDispose(llvm_ctx);
    pthread_mutex_unlock(&g_pal_jit_mutex);
    pal_jit_set_error(error_buf, error_len, "LLVMOrcCreateNewThreadSafeContextFromLLVMContext failed", NULL);
    return NULL;
  }
#endif

  LLVMOrcThreadSafeModuleRef tsm = LLVMOrcCreateNewThreadSafeModule(mod, ts_ctx);
  LLVMOrcDisposeThreadSafeContext(ts_ctx);
  if (!tsm) {
    pthread_mutex_unlock(&g_pal_jit_mutex);
    pal_jit_set_error(error_buf, error_len, "LLVMOrcCreateNewThreadSafeModule failed", NULL);
    return NULL;
  }

  /* Create an isolated JITDylib per entry to prevent symbol collisions across
   * redefinitions, :reset, failed attempts, and eval() calls. */
  LLVMOrcExecutionSessionRef es = LLVMOrcLLJITGetExecutionSession(g_pal_jit);
  LLVMOrcJITDylibRef entry_jd = NULL;
  LLVMErrorRef err = LLVMOrcExecutionSessionCreateJITDylib(es, &entry_jd, jd_name);
  if (err != LLVMErrorSuccess) {
    LLVMOrcDisposeThreadSafeModule(tsm);
    pal_jit_consume_llvm_error(err, error_buf, error_len, "CreateJITDylib");
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }

  char global_prefix = LLVMOrcLLJITGetGlobalPrefix(g_pal_jit);
  LLVMOrcDefinitionGeneratorRef proc_gen = NULL;
  err = LLVMOrcCreateDynamicLibrarySearchGeneratorForProcess(&proc_gen, global_prefix, NULL, NULL);
  if (err != LLVMErrorSuccess) {
    LLVMOrcDisposeThreadSafeModule(tsm);
    pal_jit_consume_llvm_error(err, error_buf, error_len, "DynamicLibrarySearchGeneratorForProcess");
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }
  LLVMOrcJITDylibAddGenerator(entry_jd, proc_gen);

  /* Add the parsed IR module to the isolated JITDylib (takes ownership of tsm). */
  err = LLVMOrcLLJITAddLLVMIRModule(g_pal_jit, entry_jd, tsm);
  if (err != LLVMErrorSuccess) {
    LLVMOrcDisposeThreadSafeModule(tsm);
    pal_jit_consume_llvm_error(err, error_buf, error_len, "LLVMOrcLLJITAddLLVMIRModule");
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }

  /* Materialize and resolve the session descriptor symbol in entry_jd. */
  LLVMOrcSymbolStringPoolEntryRef mangled_sym = LLVMOrcLLJITMangleAndIntern(g_pal_jit, descriptor_symbol);
  LLVMOrcCJITDylibSearchOrderElement search_order[2] = {
    { entry_jd, LLVMOrcJITDylibLookupFlagsMatchExportedSymbolsOnly },
    { NULL, LLVMOrcJITDylibLookupFlagsMatchExportedSymbolsOnly }
  };
  LLVMOrcCLookupSetElement lookup_set[2] = {
    { mangled_sym, LLVMOrcSymbolLookupFlagsRequiredSymbol },
    { NULL, LLVMOrcSymbolLookupFlagsRequiredSymbol }
  };

  PalJitLookupState lookup_st;
  memset(&lookup_st, 0, sizeof(lookup_st));
  pthread_mutex_init(&lookup_st.mu, NULL);
  pthread_cond_init(&lookup_st.cv, NULL);

  /* LLVMOrcExecutionSessionLookup takes ownership of mangled_sym. */
  LLVMOrcExecutionSessionLookup(
    es,
    LLVMOrcLookupKindStatic,
    search_order,
    1,
    lookup_set,
    1,
    pal_jit_lookup_callback,
    &lookup_st
  );

  pthread_mutex_lock(&lookup_st.mu);
  while (!lookup_st.done) {
    pthread_cond_wait(&lookup_st.cv, &lookup_st.mu);
  }
  pthread_mutex_unlock(&lookup_st.mu);
  pthread_cond_destroy(&lookup_st.cv);
  pthread_mutex_destroy(&lookup_st.mu);

  if (!lookup_st.ok) {
    pal_jit_set_error(error_buf, error_len, "LLVM ORC JIT symbol resolution failed", lookup_st.error);
    pthread_mutex_unlock(&g_pal_jit_mutex);
    return NULL;
  }

  void *addr = (void *)(uintptr_t)lookup_st.addr;
  pthread_mutex_unlock(&g_pal_jit_mutex);
  return addr;
}

__attribute__((constructor))
static void jyt_pal_jit_auto_register(void) {
  jyt_native_register_jit_compiler(jyt_pal_jit_compile_ir);
}
