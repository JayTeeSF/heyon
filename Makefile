# SPDX-License-Identifier: MPL-2.0
CC ?= cc
# PARALLELISM: a plain `make` (or `make all`, `make scratch`) with no -j uses every core. The self-host
# chain (hey-selfc -> hey-resolve -> product pipeline -> hey-full) is serial by
# construction, so more jobs only overlap the C objects and the C seed units -- the same overlap -j4
# already had. Other goals keep make's serial default, because several of them (`rebuild: clean all`,
# `fresh: distclean all`, the test aggregates) list prerequisites that must run in order.
# HEY_MAKE_JOBS=1 gives a serial build.
HEY_MAKE_JOBS ?= $(or $(HEY_BUILD_JOBS),$(shell getconf _NPROCESSORS_ONLN 2>/dev/null || nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4))
HEY_PARALLEL_GOALS := all scratch
ifeq ($(filter-out $(HEY_PARALLEL_GOALS),$(or $(MAKECMDGOALS),all)),)
ifeq ($(filter -j% j% --jobserver%,$(MAKEFLAGS)),)
MAKEFLAGS += -j$(HEY_MAKE_JOBS)
endif
endif
HEY_DEBUG_CFLAGS ?= -O0 -g -Wall -Wextra -Werror -std=c11 -pthread
HEY_RELEASE_CFLAGS ?= -O3 -DNDEBUG -Wall -Wextra -Werror -std=c11 -pthread
HEY_CFLAGS ?= $(HEY_DEBUG_CFLAGS)
# Reproducible objects: debug info and __FILE__ name sources relative to the checkout, so two checkouts of one commit build
# byte-identical hey-compile and runtime objects -- producer bytes are build-cache key terms (test/gate_reproducible_checkouts.sh).
HEY_REPRODUCIBLE_CFLAGS := -ffile-prefix-map=$(abspath .)=.
override HEY_CFLAGS += $(HEY_REPRODUCIBLE_CFLAGS)
override HEY_RELEASE_CFLAGS += $(HEY_REPRODUCIBLE_CFLAGS)
BUILD_DIR := build
RELEASE_BUILD_DIR ?= $(BUILD_DIR)/release-$(shell uname -s)-$(shell uname -m)
RELEASE_BUILD_STAMP := $(RELEASE_BUILD_DIR)/.dir
BUILD_STAMP := $(BUILD_DIR)/.dir
DEBUG_RUNTIME_OBJ := $(BUILD_DIR)/hey_runtime.o
DEBUG_RUNTIME_ARCHIVE := $(BUILD_DIR)/libhey_rt.a
RELEASE_RUNTIME_ARCHIVE := $(BUILD_DIR)/libhey_rt_release.a
RELEASE_THINLTO_ARCHIVE := $(BUILD_DIR)/libhey_rt_thinlto.a
RELEASE_THINLTO_META := $(BUILD_DIR)/libhey_rt_thinlto.a.meta
HEY_LLVM_BIN_DIR := $(firstword $(wildcard /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin))
HEY_THINLTO_CC ?= $(if $(and $(HEY_LLVM_BIN_DIR),$(wildcard $(HEY_LLVM_BIN_DIR)/clang)),$(HEY_LLVM_BIN_DIR)/clang,$(CC))
HEY_THINLTO_AR ?= $(if $(and $(HEY_LLVM_BIN_DIR),$(wildcard $(HEY_LLVM_BIN_DIR)/llvm-ar)),$(HEY_LLVM_BIN_DIR)/llvm-ar,$(or $(shell command -v llvm-ar 2>/dev/null),ar))
DEBUG_HEY_RUN_FAST_OBJ := $(BUILD_DIR)/hey_run_fast.o
DEBUG_HEY_CLI_DRIVER_OBJ := $(BUILD_DIR)/hey_cli_driver.o
RELEASE_RUNTIME_OBJ := $(RELEASE_BUILD_DIR)/hey_runtime.o
RELEASE_SELFC_RESOLVER := $(RELEASE_BUILD_DIR)/hey-resolve
VERSION := $(shell ./bin/subcmds/heyon-version current)
HEY_VERSION_DEFINE := -DHEY_VERSION=\"$(VERSION)\"
DOCKER ?= docker
DOCKER_IMAGE ?= hey:$(VERSION)
DOCKER_DEV_IMAGE ?= hey-dev:$(VERSION)
DOCKER_DEVTOOLS_IMAGE ?= hey-devtools:$(VERSION)
DOCKER_DEVTOOLS_PLATFORM ?= linux/arm64
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)
ifeq ($(UNAME_S)-$(UNAME_M),Linux-aarch64)
HEY_RUNTIME_ATOMICS_CFLAGS := -mno-outline-atomics -fno-stack-protector
else ifeq ($(UNAME_S),Linux)
HEY_RUNTIME_ATOMICS_CFLAGS := -fno-stack-protector
else
HEY_RUNTIME_ATOMICS_CFLAGS :=
endif
ifeq ($(UNAME_S),Darwin)
HOST_OS := darwin
else ifeq ($(UNAME_S),Linux)
HOST_OS := linux
else
HOST_OS := unknown
endif
# Runtime objects linked into apps: one section per function and datum, so an app link that dead-strips keeps only what it reaches (ELF --gc-sections needs this; Mach-O already splits by symbol).
HEY_RUNTIME_SECTION_CFLAGS := -ffunction-sections -fdata-sections
# The gates' build (build/ and the sanitizer builds) carries the runtime falsification hooks and the counters they move; the release build that ships never does.
HEY_TEST_HOOKS_CFLAGS := -DHEY_RUNTIME_TEST_HOOKS=1
ifeq ($(UNAME_S),Darwin)
HEY_OPENSSL_DIR ?= $(or $(HEY_OPENSSL_PREFIX),$(patsubst %/include/openssl/ssl.h,%,$(firstword $(wildcard /opt/homebrew/opt/openssl@3/include/openssl/ssl.h /usr/local/opt/openssl@3/include/openssl/ssl.h /opt/local/include/openssl/ssl.h))))
ifneq ($(HEY_OPENSSL_DIR),)
HEY_TLS_CFLAGS ?= -I$(HEY_OPENSSL_DIR)/include
HEY_TLS_LIBS ?= -L$(HEY_OPENSSL_DIR)/lib -Wl,-rpath,$(HEY_OPENSSL_DIR)/lib -Wl,-dead_strip_dylibs -lssl -lcrypto -framework Network -framework Security -framework CoreFoundation
else
HEY_TLS_CFLAGS ?=
HEY_TLS_LIBS ?= -Wl,-dead_strip_dylibs -framework Network -framework Security -framework CoreFoundation
endif
else ifeq ($(UNAME_S),Linux)
# Linux uses clean-room runtime/hey_openssl_abi.h + runtime dlopen("libssl.so.3")/("libcrypto.so.3");
# zero libssl-dev headers, zero pkg-config openssl, and zero -lssl/-lcrypto DT_NEEDED entries.
HEY_TLS_CFLAGS ?=
HEY_TLS_LIBS ?=
else
HEY_TLS_CFLAGS ?=
HEY_TLS_LIBS ?=
endif
ifeq ($(UNAME_S),Linux)
HEY_NATIVE_LOADER_LIBS ?= -ldl -lm
else
HEY_NATIVE_LOADER_LIBS ?=
endif
ifeq ($(UNAME_M),arm64)
HOST_ARCH := arm64
else ifeq ($(UNAME_M),aarch64)
HOST_ARCH := arm64
else ifeq ($(UNAME_M),x86_64)
HOST_ARCH := x64
else ifeq ($(UNAME_M),amd64)
HOST_ARCH := x64
else
HOST_ARCH := unknown
endif
DIST_PLATFORM := $(HOST_OS)-$(HOST_ARCH)
DIST_DIR := dist/hey-$(VERSION)-$(DIST_PLATFORM)
SLIM_DIST_DIR := dist/heyon-$(VERSION)-$(DIST_PLATFORM)-slim
LINUX_X64_DIST_DIR := dist/hey-$(VERSION)-linux-x64
DARWIN_ARM64_DIST_DIR := dist/hey-$(VERSION)-darwin-arm64
HEY_SDK_TOOLCHAIN_ROOT ?=
RUN_APP ?=
RUN_APP_NAME ?=
RUN_BUNDLE_DIR ?= dist/hey-$(VERSION)-$(DIST_PLATFORM)-run
INSTALL_PREFIX ?= /usr/local
RUNTIME_SRC := runtime/hey_runtime_bundle.c
RUNTIME_MEMBER_NAMES := tensor tls_crypto net_web actors_jobs io_fs_proc bigint containers core
RUNTIME_MEMBER_SRCS := $(patsubst %,runtime/hey_rt_member_%.c,$(RUNTIME_MEMBER_NAMES))
RUNTIME_MEMBER_OBJS := $(patsubst %,$(BUILD_DIR)/hey_rt_member_%.o,$(RUNTIME_MEMBER_NAMES))
RELEASE_RUNTIME_MEMBER_OBJS := $(patsubst %,$(BUILD_DIR)/hey_rt_release_member_%.o,$(RUNTIME_MEMBER_NAMES))
RELEASE_THINLTO_MEMBER_OBJS := $(patsubst %,$(BUILD_DIR)/hey_rt_thinlto_member_%.o,$(RUNTIME_MEMBER_NAMES))
RUNTIME_IMPLEMENTATION_DEPS := $(RUNTIME_MEMBER_SRCS) runtime/hey_rt_internal.h runtime/hey_opt_sketch.h runtime/hey_str.c runtime/hey_str.h \
	runtime/hey_rt_alloc.c runtime/hey_rt_errors.c runtime/hey_rt_strings.c \
	runtime/hey_rt_bigint.c runtime/hey_rt_containers.c runtime/hey_rt_bytes.c \
	runtime/hey_rt_callable.c runtime/pal_process_env.c runtime/pal_fs_io.c \
	runtime/pal_crypto.c runtime/pal_net_tls.c runtime/pal_web.c runtime/pal_ffi.c runtime/pal_tensor.c runtime/pal_gpu_kernel.c \
	runtime/hey_rt_actors.c runtime/hey_rt_workers_jobs.c \
	runtime/hey_openssl_abi.h runtime/hey_windows_schannel.c runtime/hey_windows_schannel.h \
	runtime/hey_runtime_web_shard_loop.inc runtime/hey_runtime_web_uring.inc \
	runtime/pal_tensor_policy.inc runtime/pal_tensor_metal_cuda.inc runtime/pal_tensor_matmul.inc \
	runtime/pal_tensor_api.inc runtime/pal_tensor_ops.inc runtime/pal_tensor_graph.inc
REPL_SRC := tools/hey_repl.hey
HEY_RUN_FAST_SRC := runtime/hey_run_fast.c
HEY_CLI_DRIVER_SRC := runtime/hey_cli_driver.c
HEY_CLI_DRIVER_DEPS := runtime/hey_cli_driver.h runtime/hey_driver_platform.h runtime/hey_sha256.h \
	runtime/driver_common.h runtime/driver_common.c
HOST_MULTICALL_SUBCMD_BINS := bin/heyon-compile bin/subcmds/heyon-compile bin/subcmds/heyon-phase bin/subcmds/heyon-selfc bin/subcmds/heyon-native bin/subcmds/heyon-openssl-flags bin/subcmds/heyon-toolchain bin/subcmds/heyon-help libexec/heyon-command
HOST_MULTICALL_BINS := bin/heyon bin/hey $(HOST_MULTICALL_SUBCMD_BINS)
LANGUAGE_SPECS := $(sort $(wildcard specs/language/*.hey))
REPL_SPECS := $(sort $(wildcard specs/repl/*.in))
EXAMPLE_SPECS := $(sort $(wildcard examples/*.hey))

.PHONY: value-semantics-falsification all help package-tool clean distclean rebuild fresh retest verify test test-actor-gates test-wired-regressions test-platform-regressions test-watched-red full-test examples ci language-specs example-specs native-specs native-full-test native-build-smoke sanitize-smoke actor-capacity-smoke scheduler-profile-smoke profile-smoke repl-specs repl-backend-matrix repl-selfhost-import-smoke regression-smoke docs-smoke docs-layout-smoke doc-site-canonical-smoke learning-portal-smoke doc-notation-smoke source-zip-smoke conformance-smoke compiler-contract-smoke mir-boxed-dominance-smoke version-smoke backend-world-smoke llvm-build-smoke backend-world-hang-probe-smoke llvm-actor-args-smoke llvm-expected-error-smoke llvm-build-dir-smoke llvm-toolchain-smoke dist-product-run-smoke dist-gates self-hosted-ir-handoff-smoke selfhost-llvm-emitter-smoke backend-selection-smoke backend-public-surface-smoke package-help dist dist-host dist-sdk-host dist-sdk-host-contained dist-sdk-slim dist-run-host dist-linux-x64 dist-darwin-arm64 install-host install-dist uninstall-host release-build docker-linux docker-linux-runtime docker-linux-dev docker-linux-test docker-devtools docker-devtools-arm64 docker-devtools-test

# Frozen bootstrap compilers retain their required stack limit; the canonical parser uses explicit buffers.
HEY_BUILD_STACK_KB ?= 65520
HEY_RAISE_STACK := ulimit -s $(HEY_BUILD_STACK_KB) 2>/dev/null || true;
# The self-hosted driver has one MIR consumer, the Hey LLVM emitter: MIR it cannot lower fails the build.
# Measured lane state: test/gate_stdlib_three_lanes.sh (stdlib modules, run by `make test`) and
# test/gate_examples_three_lanes.sh (examples/*.hey, run by hand).

# The APPLICATION lane's pipeline: every HIR/MIR/LLVM byte emitted by the Hey implementations.
SELFC_PIPELINE_PRODUCT := $(BUILD_DIR)/hey-selfc-pipeline-product
SELFC_PIPELINE := $(BUILD_DIR)/hey-selfc-pipeline
SELFC_RESOLVER := $(BUILD_DIR)/hey-resolve
# The native toolchain owner (tools/hey_toolchain_core.hey): the link and toolchain host of every native build.
# The C seed and the executables clang builds from it (P1); see update-seed below.
SEED_DIR ?= seed
SEED_COMPILER_UNITS := hey_selfc_pipeline=tools/hey_selfc_pipeline.hey hey_resolve=tools/hey_resolve_program.hey
SEED_BUILT_PIPELINE := $(BUILD_DIR)/hey-selfc-pipeline-seed
SEED_RESOLVER := $(BUILD_DIR)/hey-resolve-seed
# `make update-seed` is driven by the self-hosted product pipeline built from this tree.
SEED_PIPELINE ?= $(SELFC_PIPELINE_PRODUCT)
# Stage 1: compiler executables built by the committed seed compiler from this tree's compiler sources.
STAGE1_PIPELINE := $(BUILD_DIR)/hey-selfc-pipeline-stage1
STAGE1_RESOLVER := $(BUILD_DIR)/hey-resolve-stage1
TOOLCHAIN := $(BUILD_DIR)/hey-toolchain
RELEASE_TOOLCHAIN := $(RELEASE_BUILD_DIR)/hey-toolchain
# The product every smoke and maintainer target outside `test:` builds and runs with -- the `test:` prerequisites:
# bin/heyon (build/heyon -> hey-full -> hey-compile) and the product pipeline.
PRODUCT_TOOLS := $(BUILD_DIR)/heyon $(BUILD_DIR)/hey-driver $(BUILD_DIR)/hey-full $(BUILD_DIR)/hey-repl $(SELFC_PIPELINE_PRODUCT) $(HOST_MULTICALL_BINS)
# Smoke targets require product tools to exist (building missing ones from a clean tree) without racing to relink
# or re-bootstrap build/heyon and build/hey-compile in-place when multiple smoke targets run concurrently.
SMOKE_PREREQ_TOOLS = $(foreach f,$(PRODUCT_TOOLS),$(if $(wildcard $(f)),,$(f)))
SMOKE_PREREQ_HEY = $(if $(wildcard $(BUILD_DIR)/heyon),,$(BUILD_DIR)/heyon)
SMOKE_PREREQ_SELFC = $(if $(wildcard $(BUILD_DIR)/hey-selfc),,$(BUILD_DIR)/hey-selfc)
SELFC_BUILD_ARGS := build --keep-ir
BOOTSTRAP_BIN := $(BUILD_DIR)/bootstrap
HEY_BOOTSTRAP := $(BUILD_DIR)/hey-bootstrap

export ZERO_AR_DATE := 1
ifeq ($(UNAME_S),Darwin)
HEY_REPRODUCIBLE_LDFLAGS := -Wl,-oso_prefix,$(abspath .)/
HEY_DARWIN_MIN_CFLAGS := -mmacosx-version-min=13.0
else
HEY_REPRODUCIBLE_LDFLAGS :=
HEY_DARWIN_MIN_CFLAGS :=
endif

all: $(BOOTSTRAP_BIN)
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(HEY_MAKE_JOBS)

$(BOOTSTRAP_BIN): bootstrap.c runtime/hey_xz_boot.h runtime/hey_driver_platform.h runtime/hey_sha256.h | $(BUILD_STAMP)
	$(CC) -O2 -std=c11 bootstrap.c -o $@

$(HEY_BOOTSTRAP): $(BOOTSTRAP_BIN) tools/hey_bootstrap.hey tools/hey_bootstrap_cache.hey tools/hey_bootstrap_seed.hey
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --seed-only

# The platform libraries every direct native link of the runtime needs; tools/native_link_libs.{sh,hey} read them here.
.PHONY: print-native-link-libs
print-native-link-libs:
	@echo $(HEY_NATIVE_LOADER_LIBS)

help: package-help

$(BUILD_STAMP):
	mkdir -p $(BUILD_DIR)
	touch $(BUILD_STAMP)

# INV-1: both hey_abi_assert.h and hey_abi_id.h must be prerequisites, because the generated id is baked into the object's exported anchor symbol name and an #include LINE's text does not change when the included file's bytes do.
$(DEBUG_RUNTIME_OBJ): $(RUNTIME_SRC) $(RUNTIME_IMPLEMENTATION_DEPS) runtime/hey_runtime.h runtime/hey_runtime_internal.h runtime/hey_native_abi.h runtime/hey_abi_assert.h runtime/hey_abi_id.h stdlib/Version.hey | $(BUILD_STAMP)
	$(CC) $(HEY_CFLAGS) $(HEY_TEST_HOOKS_CFLAGS) $(HEY_TLS_CFLAGS) $(HEY_VERSION_DEFINE) -Iruntime $(HEY_RUNTIME_SECTION_CFLAGS) -c $(RUNTIME_SRC) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/hey_rt_member_%.o: runtime/hey_rt_member_%.c $(RUNTIME_IMPLEMENTATION_DEPS) runtime/hey_runtime.h runtime/hey_runtime_internal.h runtime/hey_native_abi.h runtime/hey_abi_assert.h runtime/hey_abi_id.h stdlib/Version.hey | $(BUILD_STAMP)
	$(CC) $(HEY_CFLAGS) $(HEY_DARWIN_MIN_CFLAGS) $(HEY_TEST_HOOKS_CFLAGS) $(HEY_TLS_CFLAGS) $(HEY_VERSION_DEFINE) -Iruntime $(HEY_RUNTIME_SECTION_CFLAGS) -c $< -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(DEBUG_RUNTIME_ARCHIVE): $(RUNTIME_MEMBER_OBJS) | $(BUILD_STAMP)
	rm -f $@.tmp.$$$$ && ar rcs $@.tmp.$$$$ $(RUNTIME_MEMBER_OBJS) && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/hey_rt_release_member_%.o: runtime/hey_rt_member_%.c $(RUNTIME_IMPLEMENTATION_DEPS) runtime/hey_runtime.h runtime/hey_runtime_internal.h runtime/hey_native_abi.h runtime/hey_abi_assert.h runtime/hey_abi_id.h stdlib/Version.hey | $(BUILD_STAMP)
	$(CC) $(HEY_RELEASE_CFLAGS) $(HEY_DARWIN_MIN_CFLAGS) $(HEY_RUNTIME_ATOMICS_CFLAGS) -DHEY_RELEASE_RUNTIME=1 $(HEY_TLS_CFLAGS) $(HEY_VERSION_DEFINE) -Iruntime $(HEY_RUNTIME_SECTION_CFLAGS) -c $< -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(RELEASE_RUNTIME_ARCHIVE): $(RELEASE_RUNTIME_MEMBER_OBJS) | $(BUILD_STAMP)
	rm -f $@.tmp.$$$$ && ZERO_AR_DATE=1 ar rcs $@.tmp.$$$$ $(RELEASE_RUNTIME_MEMBER_OBJS) && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/hey_rt_thinlto_member_%.o: runtime/hey_rt_member_%.c $(RUNTIME_IMPLEMENTATION_DEPS) runtime/hey_runtime.h runtime/hey_runtime_internal.h runtime/hey_native_abi.h runtime/hey_abi_assert.h runtime/hey_abi_id.h stdlib/Version.hey | $(BUILD_STAMP)
	$(HEY_THINLTO_CC) $(HEY_RELEASE_CFLAGS) -flto=thin $(HEY_DARWIN_MIN_CFLAGS) $(HEY_RUNTIME_ATOMICS_CFLAGS) -DHEY_RELEASE_RUNTIME=1 $(HEY_TLS_CFLAGS) $(HEY_VERSION_DEFINE) -Iruntime $(HEY_RUNTIME_SECTION_CFLAGS) -c $< -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(RELEASE_THINLTO_ARCHIVE): $(RELEASE_THINLTO_MEMBER_OBJS) | $(BUILD_STAMP)
	rm -f $@.tmp.$$$$ && ZERO_AR_DATE=1 $(HEY_THINLTO_AR) rcs $@.tmp.$$$$ $(RELEASE_THINLTO_MEMBER_OBJS) && mv -f $@.tmp.$$$$ $@

$(RELEASE_THINLTO_META): $(RELEASE_THINLTO_ARCHIVE) | $(BUILD_STAMP)
	@p="$(BUILD_DIR)/.thinlto_probe.$$$$"; \
	printf 'void _hey_lto_probe(void) {}\n' > "$$p.c" && \
	$(HEY_THINLTO_CC) $(HEY_RELEASE_CFLAGS) $(HEY_DARWIN_MIN_CFLAGS) $(HEY_RUNTIME_ATOMICS_CFLAGS) -S -emit-llvm "$$p.c" -o "$$p.ll" && \
	dl=$$(grep '^target datalayout' "$$p.ll" | sed 's/.*= "\(.*\)"/\1/') && \
	at=$$(grep '^attributes #0 = {' "$$p.ll" | sed 's/.*\("target-cpu"[^}]*\)}/\1/' | sed 's/[[:space:]]*$$//') && \
	printf 'datalayout=%s\nattrs=%s\n' "$$dl" "$$at" > $@.tmp.$$$$ && \
	rm -f "$$p.c" "$$p.ll" && mv -f $@.tmp.$$$$ $@

SELFC_FRONTEND_SOURCES := \
	compiler/generated/HeyOperatorTokens.hey \
	compiler/generated/final_syntax/HeyFinalSyntaxNames.hey \
	compiler/generated/final_syntax/HeyFinalSyntaxNodes.hey \
	compiler/generated/final_syntax/HeyFinalSyntaxOperators.hey \
	stdlib/Bytes.hey \
	stdlib/Cli.hey \
	stdlib/Collections.hey \
	stdlib/Crypto.hey \
	stdlib/Env.hey \
	stdlib/Files.hey \
	stdlib/HeyDiagnostics.hey \
	stdlib/HeyEheyTemplate.hey \
	stdlib/HeyXFrontend.hey \
	stdlib/HeyHir.hey \
	stdlib/HeyHirGraph.hey \
	stdlib/HeyWorkerConstructors.hey \
	stdlib/HeyHirInference.hey \
	stdlib/HeyHirExpressions.hey \
	stdlib/HeyHirModules.hey \
	stdlib/HeyHirStatements.hey \
	stdlib/HeyHirTypes.hey \
	stdlib/HeyIr.hey \
	stdlib/HeyIntRanges.hey \
	stdlib/HeyMirBackendPrep.hey \
	stdlib/HeyMirResultAbi.hey \
	stdlib/HeyMirFacts.hey \
	stdlib/HeyMirPhysical.hey \
	stdlib/HeyMirLiveness.hey \
	stdlib/HeyLiteralData.hey \
	stdlib/HeyMir.hey \
	stdlib/HeyMirC.hey \
	stdlib/HeyMirLinkPlan.hey \
	stdlib/HeyMirLlvm.hey \
	stdlib/HeyGpuCodegen.hey \
	stdlib/HeyMirLowering.hey \
	stdlib/HeyMirOwnership.hey \
	stdlib/HeyMirSsa.hey \
	stdlib/HeyMirTier0.hey \
	stdlib/HeyMirVerify.hey \
	stdlib/HeyMirWarnings.hey \
	stdlib/HeyTargetProfile.hey \
	stdlib/HeyNames.hey \
	stdlib/HeyPhaseProfile.hey \
	stdlib/HeyModuleCache.hey \
	stdlib/HeyProgramResolution.hey \
	stdlib/HeyResolutionAttachment.hey \
	stdlib/HeySelectorNormalize.hey \
	stdlib/HeySource.hey \
	stdlib/HeySymbolInterner.hey \
	stdlib/HeySyntaxBuffer.hey \
	stdlib/HeySyntaxTree.hey \
	stdlib/HeyTokenBuffer.hey \
	stdlib/HeyTokens.hey \
	stdlib/Json.hey \
	stdlib/Process.hey \
	stdlib/Ranges.hey \
	stdlib/Result.hey \
	stdlib/Text.hey \
	stdlib/Time.hey \
	stdlib/Version.hey \
	stdlib/runtime_bindings/HeyPrelude.hey \
	tools/hey_compile_request.hey \
	tools/hey_compiler_execution.hey \
	tools/hey_resolve_program.hey \
	tools/hey_selfc_pipeline.hey
SELFC_COMPILER_SOURCES := $(SELFC_FRONTEND_SOURCES)

.PHONY: update-seed check-seed
update-seed: $(HEY_BOOTSTRAP) $(SELFC_PIPELINE_PRODUCT) $(BUILD_DIR)/heyon $(HOST_MULTICALL_BINS) tools/hey_abi_id.hey
	./bin/heyon tools/hey_abi_id.hey --emit
	$(HEY_RAISE_STACK) ./$(HEY_BOOTSTRAP) update-seed --out $(SEED_DIR) --pipeline $(SEED_PIPELINE) --lower $(BUILD_DIR)/update-seed-work $(SEED_COMPILER_UNITS)
	rm -rf $(BUILD_DIR)/update-seed-work

check-seed: $(HEY_BOOTSTRAP)
	$(HEY_RAISE_STACK) ./$(HEY_BOOTSTRAP) update-seed --check $(SEED_DIR)

$(SEED_BUILT_PIPELINE): $(SEED_DIR)/SHA256SUMS bootstrap.c runtime/hey_xz_boot.h $(RUNTIME_SRC) $(RUNTIME_IMPLEMENTATION_DEPS) runtime/hey_abi_id.h | $(BUILD_STAMP)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --seed-only

$(SEED_RESOLVER): $(SEED_BUILT_PIPELINE)
	@test -f $@

$(STAGE1_PIPELINE): $(SEED_BUILT_PIPELINE) $(SELFC_COMPILER_SOURCES)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(HEY_MAKE_JOBS) stage1

$(STAGE1_RESOLVER): $(STAGE1_PIPELINE)
	@test -f $@

$(DEBUG_HEY_RUN_FAST_OBJ): $(HEY_RUN_FAST_SRC) $(HEY_CLI_DRIVER_DEPS) runtime/compiler_input_directory.h stdlib/Version.hey | $(BUILD_STAMP)
	$(CC) $(HEY_CFLAGS) -O2 $(HEY_TEST_HOOKS_CFLAGS) $(HEY_VERSION_DEFINE) -Iruntime -c $(HEY_RUN_FAST_SRC) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(DEBUG_HEY_CLI_DRIVER_OBJ): $(HEY_CLI_DRIVER_SRC) $(HEY_CLI_DRIVER_DEPS) stdlib/Version.hey | $(BUILD_STAMP)
	$(CC) $(HEY_CFLAGS) -O2 $(HEY_VERSION_DEFINE) -Iruntime -c $(HEY_CLI_DRIVER_SRC) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/hey-compile: $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) | $(BUILD_STAMP)
	$(CC) $(HEY_CFLAGS) -O2 $(HEY_REPRODUCIBLE_LDFLAGS) $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/hey-selfc: $(BUILD_DIR)/hey-compile $(SELFC_COMPILER_SOURCES) | $(BUILD_STAMP)
	cp -f $(BUILD_DIR)/hey-compile $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(SELFC_RESOLVER): $(BUILD_DIR)/hey-compile $(STAGE1_PIPELINE) $(STAGE1_RESOLVER) $(SELFC_COMPILER_SOURCES)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(HEY_MAKE_JOBS) fixpoint

$(SELFC_PIPELINE_PRODUCT): $(BUILD_DIR)/hey-compile $(SELFC_RESOLVER) $(STAGE1_PIPELINE) $(SELFC_COMPILER_SOURCES)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(HEY_MAKE_JOBS) fixpoint

$(SELFC_PIPELINE): $(SELFC_PIPELINE_PRODUCT)
	cp -f $< $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@
	if [ -f $<.build-cache.json ]; then cp -f $<.build-cache.json $@.build-cache.json.tmp.$$$$ && mv -f $@.build-cache.json.tmp.$$$$ $@.build-cache.json; fi

$(BUILD_DIR)/hey-full: $(SELFC_PIPELINE_PRODUCT) $(BUILD_DIR)/hey-compile $(SELFC_RESOLVER) tools/hey_driver.hey tools/hey_driver_cli.hey tools/hey_driver_pipeline.hey tools/hey_driver_runtime_cache.hey tools/hey_driver_targets.hey tools/hey_driver_target_mgr.hey tools/hey_build_self.hey tools/hey_run.hey tools/hey_toolchain_core.hey tools/hey_toolchain_test.hey tools/hey_repl.hey
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(HEY_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(HEY_MAKE_JOBS)

$(BUILD_DIR)/hey-driver $(TOOLCHAIN) $(BUILD_DIR)/hey-repl: $(BUILD_DIR)/hey-full
	@test -f $@

$(BUILD_DIR)/heyon: $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) | $(BUILD_STAMP)
	$(CC) $(HEY_CFLAGS) -O2 $(HEY_REPRODUCIBLE_LDFLAGS) $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

bin/heyon: $(BUILD_DIR)/heyon
	@mkdir -p $(dir $@)
	cp -f $< $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

bin/hey: bin/heyon
	@mkdir -p $(dir $@)
	ln -sfn heyon $@

$(HOST_MULTICALL_SUBCMD_BINS): $(BUILD_DIR)/hey-compile
	@mkdir -p $(dir $@)
	cp -f $< $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(RELEASE_BUILD_STAMP):
	mkdir -p $(RELEASE_BUILD_DIR)
	touch $(RELEASE_BUILD_STAMP)

$(RELEASE_TOOLCHAIN): $(BOOTSTRAP_BIN) $(SELFC_COMPILER_SOURCES) $(RUNTIME_SRC) $(RUNTIME_IMPLEMENTATION_DEPS) $(HEY_RUN_FAST_SRC) $(HEY_CLI_DRIVER_SRC) $(HEY_CLI_DRIVER_DEPS) tools/hey_driver.hey tools/hey_driver_cli.hey tools/hey_driver_pipeline.hey tools/hey_driver_runtime_cache.hey tools/hey_driver_targets.hey tools/hey_driver_target_mgr.hey tools/hey_build_self.hey tools/hey_run.hey tools/hey_repl.hey tools/hey_package.hey stdlib/PackageAudit.hey tools/hey_toolchain.hey tools/hey_toolchain_core.hey tools/hey_packager.hey tools/hey_install.hey stdlib/Version.hey | $(RELEASE_BUILD_STAMP)
	$(HEY_RAISE_STACK) RELEASE_BUILD_DIR=$(RELEASE_BUILD_DIR) ./$(BOOTSTRAP_BIN) --jobs $(HEY_MAKE_JOBS) release-build

$(RELEASE_BUILD_DIR)/heyon $(RELEASE_BUILD_DIR)/hey-driver $(RELEASE_BUILD_DIR)/hey-full $(RELEASE_BUILD_DIR)/hey-selfc $(RELEASE_SELFC_RESOLVER) $(RELEASE_BUILD_DIR)/hey-package $(RELEASE_BUILD_DIR)/hey-selfc-pipeline $(RELEASE_BUILD_DIR)/hey-selfc-pipeline-product $(RELEASE_RUNTIME_OBJ): $(RELEASE_TOOLCHAIN)
	@test -f $@

package-tool: $(PRODUCT_TOOLS)
	./bin/heyon build tools/hey_package.hey -o $(BUILD_DIR)/hey-package-llvm

clean:
	@i=0; while [ $$i -lt 3 ]; do rm -rf $(BUILD_DIR) 2>/dev/null && exit 0; i=$$((i + 1)); sleep 1; done; \
	chmod -R u+w $(BUILD_DIR) 2>/dev/null || true; \
	find $(BUILD_DIR) -depth -mindepth 1 -exec rm -rf {} + 2>/dev/null || true; \
	rmdir $(BUILD_DIR) 2>/dev/null || true; \
	test ! -e $(BUILD_DIR)

distclean: clean
	rm -rf .hey .hey bootstrap $(HOST_MULTICALL_BINS) bin/heyon-package bin/heyon-packager bin/heyon-install bin/heyon-compile bin/heyon-package bin/heyon-packager bin/heyon-install bin/heyon-lsp bin/heyon-fix bin/heyon-rebrand bin/heyon-audit bin/heyon-explain

rebuild: clean all

fresh: distclean all

.PHONY: scratch build-cache-stats build-cache-prune
scratch:
	$(MAKE) clean
	$(MAKE) all HEY_BUILD_SCRATCH=1

build-cache-stats: $(HEY_BOOTSTRAP)
	@./$(HEY_BOOTSTRAP) cache stats

build-cache-prune: $(HEY_BOOTSTRAP)
	@./$(HEY_BOOTSTRAP) cache prune

# BUILD MODES: focused = fastest path to a current self-host compiler, never cleans and never removes a reusable artifact; fast = focused plus the observability contracts; full = the complete `all` product set plus those contracts. Every mode prints a machine-readable receipt line so a caller can assert which one ran.
.PHONY: build-focused build-fast build-full checkout-env-receipt

# CHECKOUT ENVIRONMENT RECEIPT: a shell last used in ANOTHER Hey checkout leaks that checkout's compiler, driver, build dir and caches into this one, presenting as an unexplained cold rebuild rather than an error -- so every build mode states which checkout-sensitive variables are in force, foreign values are a hard stop (override with HEY_ALLOW_FOREIGN_ENV=1), and cache directories are REPORTED but never fatal.
CHECKOUT_SENSITIVE_VARS := HEY_ROOT HEY_STDLIB_PATH HEY_COMPILER_BUILD_DIR
CHECKOUT_CACHE_VARS := HEY_CACHE_HOME HEY_PARSER_CACHE_DIR HEY_RUN_CACHE_DIR HEY_SOURCE_INDEX_CACHE_DIR HEY_RUNTIME_OBJECT_CACHE_DIR

checkout-env-receipt:
	@root='$(abspath .)'; leaked=0; \
	for name in $(CHECKOUT_SENSITIVE_VARS); do \
	  eval "value=\$$$$name"; \
	  [ -n "$$value" ] || continue; \
	  case "$$value" in \
	    "$$root"|"$$root"/*) printf 'hey_env=%s scope=this-checkout\n' "$$name" ;; \
	    /*) printf 'hey_env_leak=%s value=%s\n' "$$name" "$$value" >&2; leaked=1 ;; \
	    *) printf 'hey_env=%s scope=relative value=%s\n' "$$name" "$$value" ;; \
	  esac; \
	done; \
	for name in $(CHECKOUT_CACHE_VARS); do \
	  eval "value=\$$$$name"; \
	  [ -n "$$value" ] && printf 'hey_env_cache=%s value=%s\n' "$$name" "$$value"; \
	done; \
	if [ "$$leaked" = 1 ] && [ "$${HEY_ALLOW_FOREIGN_ENV:-0}" != 1 ]; then \
	  printf '%s\n' 'A checkout-sensitive variable points outside this tree. Unset foreign HEY_* variables (or run `. ./libexec/hey-hermetic-env.sh` from the repository root), or set HEY_ALLOW_FOREIGN_ENV=1 to accept it deliberately.' >&2; \
	  exit 65; \
	fi; \
	printf 'hey_env_receipt=ok root=%s leaked=%s\n' "$$root" "$$leaked"

build-focused: checkout-env-receipt $(BUILD_DIR)/hey-selfc
	@if [ -x bin/heyon ] && [ -x $(BUILD_DIR)/hey-driver ]; then \
	  $(HEY_RAISE_STACK) ./bin/heyon build-self focused --jobs $(HEY_MAKE_JOBS); \
	else \
	  printf 'hey_build_mode=focused cleaned=false reusable_pipeline=preserved target=%s\n' '$(BUILD_DIR)/hey-selfc'; \
	fi
	@ls -1 $(BUILD_DIR)/hey-selfc-pipeline-* 2>/dev/null | sed 's/^/hey_build_reused_pipeline=/' || true

build-fast: build-focused
	@printf 'hey_build_mode=fast cleaned=false\n'

build-full: checkout-env-receipt
	@if [ -x bin/heyon ] && [ -x $(BUILD_DIR)/hey-driver ]; then \
	  $(HEY_RAISE_STACK) ./bin/heyon build-self full --jobs $(HEY_MAKE_JOBS); \
	else \
	  $(MAKE) all; \
	  printf 'hey_build_mode=full cleaned=false\n'; \
	fi

release-build: $(RELEASE_TOOLCHAIN) $(RELEASE_BUILD_DIR)/heyon $(RELEASE_BUILD_DIR)/hey-driver $(RELEASE_BUILD_DIR)/hey-full $(RELEASE_BUILD_DIR)/hey-selfc $(RELEASE_SELFC_RESOLVER) $(RELEASE_BUILD_DIR)/hey-package $(RELEASE_BUILD_DIR)/hey-selfc-pipeline $(RELEASE_BUILD_DIR)/hey-selfc-pipeline-product $(RELEASE_RUNTIME_OBJ)

retest: clean test

# Ehy templates are compiled with the program, so the Ehy programs
# are held to their spec blocks on the compiled route by test/gate_ehy_compiled_programs.sh, which owns the list.
EHY_COMPILED_PROGRAMS := $(shell sh test/gate_ehy_compiled_programs.sh --list)

language-specs: $(PRODUCT_TOOLS)
	@set -e; for spec in $(filter-out $(EHY_COMPILED_PROGRAMS),$(LANGUAGE_SPECS)); do echo "hey spec $$spec"; ./bin/heyon test $$spec; done
	sh test/gate_ehy_compiled_programs.sh

example-specs: $(PRODUCT_TOOLS)
	@set -e; for example in $(filter-out $(EHY_COMPILED_PROGRAMS),$(EXAMPLE_SPECS)); do echo "hey example $$example"; ./bin/heyon test $$example; done
	sh test/gate_ehy_compiled_programs.sh

native-specs: $(PRODUCT_TOOLS)
	@set -e; for spec in $(filter-out $(EHY_COMPILED_PROGRAMS),$(LANGUAGE_SPECS)); do echo "hey spec $$spec"; ./bin/heyon test $$spec; done
	sh test/gate_ehy_compiled_programs.sh

native-full-test: $(PRODUCT_TOOLS)
	./bin/heyon test --all

# Product builds and their program output.
native-build-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/heyon build examples/imports_main.hey -o $(BUILD_DIR)/imports-app
	./$(BUILD_DIR)/imports-app | grep -E 'Hello, Ada|Ada: 2' >/dev/null
	./bin/heyon build examples/hello.hey -o $(BUILD_DIR)/hello-native
	./$(BUILD_DIR)/hello-native | grep 'Hello, world' >/dev/null
	./bin/heyon build specs/language/230_typed_ir_compression_native.hey -o $(BUILD_DIR)/typed-ir-compression
	./$(BUILD_DIR)/typed-ir-compression | grep '^5$$' >/dev/null
	# RED control: a planted wrong expected value must not match.
	! ./$(BUILD_DIR)/typed-ir-compression | grep '^6$$' >/dev/null
	./bin/heyon build specs/language/240_typed_function_native.hey -o $(BUILD_DIR)/typed-function-native
	./$(BUILD_DIR)/typed-function-native | grep -E '^42$$|^84$$' >/dev/null
	./bin/heyon build specs/language/260_json_string_key_fast_path.hey -o $(BUILD_DIR)/json-string-key-fast
	./$(BUILD_DIR)/json-string-key-fast | grep 'Ada' >/dev/null
	./bin/heyon build specs/language/300_streaming_file_and_parse_primitives.hey -o $(BUILD_DIR)/stream-parse-native
	./$(BUILD_DIR)/stream-parse-native | grep '^123$$' >/dev/null
	./bin/heyon build examples/pooled_counter.hey -o $(BUILD_DIR)/pooled-counter
	./$(BUILD_DIR)/pooled-counter | grep 'visits: 2' >/dev/null

scheduler-profile-smoke: $(PRODUCT_TOOLS)
	test/regression_scheduler_profile_matrix.sh
	test/regression_scheduler_contention_reduction.sh
	test/regression_generation2_scheduler.sh

# The product profiles its own compiled binary.
profile-smoke: $(PRODUCT_TOOLS)
	rm -rf $(BUILD_DIR)/profile-smoke
	./bin/subcmds/heyon-profile-native test/fixtures/workloads/c10k_actor_ping.hey --out $(BUILD_DIR)/profile-smoke >/dev/null
	test -s $(BUILD_DIR)/profile-smoke/report.txt

repl-specs: $(SMOKE_PREREQ_TOOLS)
	@set -e; for spec in $(REPL_SPECS); do echo "hey repl spec $$spec"; test/run_repl_spec.sh $$spec; done

repl-backend-matrix: $(SMOKE_PREREQ_SELFC) $(SMOKE_PREREQ_TOOLS)
	test/run_repl_backend_matrix.sh

repl-selfhost-import-smoke: $(SMOKE_PREREQ_TOOLS)
	test/run_repl_selfhost_import_smoke.sh

actor-capacity-smoke: all
	./bin/heyon build test/fixtures/workloads/actor_capacity.hey -o $(BUILD_DIR)/actor-capacity-smoke >/dev/null
	$(BUILD_DIR)/actor-capacity-smoke 10000 80 > $(BUILD_DIR)/actor-capacity-smoke.out
	grep '^status=ok$$' $(BUILD_DIR)/actor-capacity-smoke.out >/dev/null
	grep '^actors=10000$$' $(BUILD_DIR)/actor-capacity-smoke.out >/dev/null

doc-notation-smoke:
	! grep -R "push(xs" README.md docs/developers/00-quick-start.md docs/developers/01-language-guide.md docs/developers/10-repl-recipes.md docs/developers/tutorial.md examples >/dev/null
	! grep -R "push(items" examples >/dev/null

# Actor shutdown gate: interpreter actor paths stay data-race free (TSan strict) and memory-error free during execution (ASan with detect_leaks=0 -- the end-of-process leak audit is a separate ledgered item).
SANITIZE_SMOKE_SPECS := specs/language/975_named_jobs_reliability.hey specs/language/976_named_jobs_cancellation.hey specs/language/981_named_jobs_adaptive_scaling.hey specs/language/986_named_jobs_partitioned.hey specs/language/988_thin_job_declaration.hey specs/language/991_scheduler_contention_reduction.hey specs/language/992_generation2_scheduler.hey specs/language/993_reactor_persistent_registration_stress.hey specs/language/030_actor_echo.hey specs/language/100_supervisor_restart.hey
TSAN_CC ?= $(CC)
ASAN_CC ?= $(CC)
ifeq ($(shell uname -s),Linux)
ASAN_SMOKE_OPTIONS ?= detect_leaks=1
else
ASAN_SMOKE_OPTIONS ?= detect_leaks=0
endif
ASAN_UBSAN_FLAGS ?= -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer

sanitize-smoke: $(SMOKE_PREREQ_TOOLS)
	@mkdir -p $(BUILD_DIR)/sanitize-bins
	@for spec in $(SANITIZE_SMOKE_SPECS); do \
	  echo "tsan $$spec"; \
	  safe=$$(printf '%s' "$$spec" | tr '/.' '__'); \
	  HEY_LLVM_CC="$(TSAN_CC) -fsanitize=thread -fno-omit-frame-pointer" ./bin/heyon build "$$spec" -o "$(BUILD_DIR)/sanitize-bins/tsan-$$safe" >/dev/null || exit 1; \
	  "$(BUILD_DIR)/sanitize-bins/tsan-$$safe" >/dev/null 2>$(BUILD_DIR)/sanitize-tsan.log || { cat $(BUILD_DIR)/sanitize-tsan.log; exit 1; }; \
	  if grep -q "WARNING: ThreadSanitizer" $(BUILD_DIR)/sanitize-tsan.log; then cat $(BUILD_DIR)/sanitize-tsan.log; exit 1; fi; \
	done
	@for spec in $(SANITIZE_SMOKE_SPECS); do \
	  echo "asan+ubsan $$spec"; \
	  safe=$$(printf '%s' "$$spec" | tr '/.' '__'); \
	  HEY_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/heyon build "$$spec" -o "$(BUILD_DIR)/sanitize-bins/asan-$$safe" >/dev/null || exit 1; \
	  ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) "$(BUILD_DIR)/sanitize-bins/asan-$$safe" >/dev/null 2>$(BUILD_DIR)/sanitize-asan.log || { cat $(BUILD_DIR)/sanitize-asan.log; exit 1; }; \
	done
	@echo "tsan reactor shutdown program"
	@HEY_LLVM_CC="$(TSAN_CC) -fsanitize=thread -fno-omit-frame-pointer" ./bin/heyon build test/fixtures/compiler/reactor_shutdown_app.hey -o $(BUILD_DIR)/sanitize-bins/reactor-tsan >/dev/null
	@$(BUILD_DIR)/sanitize-bins/reactor-tsan >/dev/null 2>$(BUILD_DIR)/sanitize-reactor-tsan.log || { cat $(BUILD_DIR)/sanitize-reactor-tsan.log; exit 1; }
	@! grep -q "WARNING: ThreadSanitizer" $(BUILD_DIR)/sanitize-reactor-tsan.log
	@echo "asan+ubsan reactor shutdown program"
	@HEY_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/heyon build test/fixtures/compiler/reactor_shutdown_app.hey -o $(BUILD_DIR)/sanitize-bins/reactor-asan >/dev/null
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) $(BUILD_DIR)/sanitize-bins/reactor-asan >/dev/null 2>$(BUILD_DIR)/sanitize-reactor-asan.log || { cat $(BUILD_DIR)/sanitize-reactor-asan.log; exit 1; }
	@echo "tsan I5 refcount field: actor.send + Jobs.enqueue, with and without HEY_RC_ASSERT"
	@HEY_LLVM_CC="$(TSAN_CC) -fsanitize=thread -fno-omit-frame-pointer" ./bin/heyon build test/fixtures/compiler/rc_field_tsan_workload.hey -o $(BUILD_DIR)/sanitize-bins/rcfield-tsan >/dev/null
	@for mode in "" 1; do \
	  HEY_RC_ASSERT=$$mode $(BUILD_DIR)/sanitize-bins/rcfield-tsan >/dev/null 2>$(BUILD_DIR)/sanitize-rcfield-tsan.log || { cat $(BUILD_DIR)/sanitize-rcfield-tsan.log; exit 1; }; \
	  if grep -q "WARNING: ThreadSanitizer" $(BUILD_DIR)/sanitize-rcfield-tsan.log; then cat $(BUILD_DIR)/sanitize-rcfield-tsan.log; exit 1; fi; \
	  if grep -q "HEY_RC_ASSERT violation" $(BUILD_DIR)/sanitize-rcfield-tsan.log; then cat $(BUILD_DIR)/sanitize-rcfield-tsan.log; exit 1; fi; \
	done
	@echo "asan+ubsan I5 refcount field: actor.send + Jobs.enqueue, with and without HEY_RC_ASSERT"
	@HEY_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/heyon build test/fixtures/compiler/rc_field_tsan_workload.hey -o $(BUILD_DIR)/sanitize-bins/rcfield-asan >/dev/null
	@for mode in "" 1; do \
	  ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) HEY_RC_ASSERT=$$mode $(BUILD_DIR)/sanitize-bins/rcfield-asan >/dev/null 2>$(BUILD_DIR)/sanitize-rcfield-asan.log || { cat $(BUILD_DIR)/sanitize-rcfield-asan.log; exit 1; }; \
	  if grep -q "ERROR: AddressSanitizer" $(BUILD_DIR)/sanitize-rcfield-asan.log; then cat $(BUILD_DIR)/sanitize-rcfield-asan.log; exit 1; fi; \
	done
	@echo "asan+ubsan I5 copy-on-write value-semantics workload"
	@HEY_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/heyon build test/fixtures/compiler/rc_cow_ab_workload.hey -o $(BUILD_DIR)/sanitize-bins/rccow-asan >/dev/null
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) $(BUILD_DIR)/sanitize-bins/rccow-asan >/dev/null 2>$(BUILD_DIR)/sanitize-rccow-asan.log || { cat $(BUILD_DIR)/sanitize-rccow-asan.log; exit 1; }
	@if grep -q "ERROR: AddressSanitizer" $(BUILD_DIR)/sanitize-rccow-asan.log; then cat $(BUILD_DIR)/sanitize-rccow-asan.log; exit 1; fi
	@echo "asan+ubsan web bounded connection pool"
	@HEY_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/heyon build test/fixtures/web_conn_pool/serve_pool_finite.hey -o $(BUILD_DIR)/sanitize-bins/pool-asan >/dev/null
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) $(BUILD_DIR)/sanitize-bins/pool-asan >/dev/null 2>$(BUILD_DIR)/sanitize-pool-asan.log || { cat $(BUILD_DIR)/sanitize-pool-asan.log; exit 1; }
	@! grep -q "AddressSanitizer" $(BUILD_DIR)/sanitize-pool-asan.log || { cat $(BUILD_DIR)/sanitize-pool-asan.log; exit 1; }
	@echo "asan+ubsan web bounded connection pool SATURATED past its bound"
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) HEY_WEB_MAX_CONNECTIONS=2 $(BUILD_DIR)/sanitize-bins/pool-asan >/dev/null 2>$(BUILD_DIR)/sanitize-pool-asan-saturated.log || { cat $(BUILD_DIR)/sanitize-pool-asan-saturated.log; exit 1; }
	@! grep -q "AddressSanitizer" $(BUILD_DIR)/sanitize-pool-asan-saturated.log || { cat $(BUILD_DIR)/sanitize-pool-asan-saturated.log; exit 1; }
	@echo "sanitize-smoke ok"

docs-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/heyon tools/check_markdown_links.hey | grep 'docs ok' >/dev/null
	./bin/heyon tools/check_tutorial_docs.hey | grep 'tutorial docs ok' >/dev/null
	./bin/heyon tools/check_docs_information_architecture.hey | grep 'developer docs information architecture ok' >/dev/null
	./bin/heyon tour verify | grep 'tour verify ok lessons=8' >/dev/null
	./bin/heyon challenge verify | grep 'challenge verify ok challenges=4' >/dev/null
	./bin/heyon learn build --out $(BUILD_DIR)/docs-learning-portal | grep 'static learning portal build ok' >/dev/null
	./bin/heyon tools/check_ergonomic_examples.hey | grep 'ergonomic docs and examples ok' >/dev/null

learning-portal-smoke: all
	test/regression_learning_portal_product_lane.sh
	test/regression_learning_portal.sh

docs-layout-smoke:
	rm -rf $(BUILD_DIR)/docs-layout-reference $(BUILD_DIR)/docs-layout-water
	./bin/heyon doc-site --source . --out $(BUILD_DIR)/docs-layout-reference --kind developers --theme reference --layout sidebar --jobs 2 >/dev/null
	./bin/heyon doc-site --source . --out $(BUILD_DIR)/docs-layout-water --kind developers --theme water --layout topbar --jobs 2 >/dev/null
	grep 'docs-layout-sidebar' $(BUILD_DIR)/docs-layout-reference/index.html >/dev/null
	grep 'docs-layout-topbar' $(BUILD_DIR)/docs-layout-water/index.html >/dev/null
	grep 'water.css' $(BUILD_DIR)/docs-layout-water/index.html >/dev/null
	test -f $(BUILD_DIR)/docs-layout-reference/docs__developers__workers.html
	test -f $(BUILD_DIR)/docs-layout-reference/docs__developers__00-quick-start.html
	test -f $(BUILD_DIR)/docs-layout-reference/docs__developers__01-language-guide.html
	test -f $(BUILD_DIR)/docs-layout-reference/docs__developers__04-browser-playground.html
	test -f $(BUILD_DIR)/docs-layout-reference/docs__developers__concurrency-and-jobs.html
	test -f $(BUILD_DIR)/docs-layout-reference/docs__developers__stdlib__collections.html
	test -f $(BUILD_DIR)/docs-layout-reference/learn/index.html
	test -f $(BUILD_DIR)/docs-layout-reference/learn/assets/hey-browser.js
	test -f $(BUILD_DIR)/docs-layout-water/learn/index.html
	! grep -R '/api/run' $(BUILD_DIR)/docs-layout-reference/learn $(BUILD_DIR)/docs-layout-water/learn >/dev/null
	! grep -R 'bootstrap@' $(BUILD_DIR)/docs-layout-reference $(BUILD_DIR)/docs-layout-water >/dev/null
	grep '<link rel="canonical" href="https://hey-lang.org/docs/index.html">' $(BUILD_DIR)/docs-layout-reference/index.html >/dev/null
	grep '<link rel="canonical" href="https://hey-lang.org/docs/docs__developers__workers.html">' $(BUILD_DIR)/docs-layout-reference/docs__developers__workers.html >/dev/null

doc-site-canonical-smoke: all
	test/regression_doc_site_canonical.sh

version-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/subcmds/heyon-version current | grep '^$(VERSION)$$' >/dev/null
	./bin/subcmds/heyon-version current-tag | grep '^v$(VERSION)$$' >/dev/null
	./bin/subcmds/heyon-version next | grep '^[0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*$$' >/dev/null
	test "$$(./bin/subcmds/heyon-version next)" != "$(VERSION)"
	./bin/heyon test specs/language/675_version_module_single_source.hey
	./bin/heyon --version | grep '^$(VERSION)$$' >/dev/null
	./bin/heyon -i --version | grep '^$(VERSION)$$' >/dev/null
	./libexec/test --version | grep '^$(VERSION)$$' >/dev/null
	./libexec/hey-zip-source --version | grep '^$(VERSION)$$' >/dev/null
	! grep -R "^VERSION=\"0\.99\." bin >/dev/null
	! grep -R "printf '0\.99\.[0-9][0-9]*a\\n'" bin >/dev/null

source-zip-smoke: $(SMOKE_PREREQ_TOOLS)
	./libexec/hey-zip-source --out $(BUILD_DIR)/source-zip-smoke.zip >/dev/null
	./bin/heyon tools/check_source_archive.hey $(BUILD_DIR)/source-zip-smoke.zip $(BUILD_DIR)/source-zip-smoke-extract
	test/regression_source_zip_apply_success.sh $(BUILD_DIR)/source-zip-smoke.zip

conformance-smoke: $(SMOKE_PREREQ_TOOLS)
	./libexec/test --conformance

compiler-contract-smoke: $(SMOKE_PREREQ_TOOLS)
	./libexec/test --compiler-contract

mir-boxed-dominance-smoke: $(SMOKE_PREREQ_TOOLS)
	test/regression_mir_boxed_branch_dominance.sh

regression-smoke: $(SMOKE_PREREQ_TOOLS)
	test/regression_boolean_short_circuit.sh
	test/regression_import_case_alias.sh
	sh test/gate_stdlib_sidecar_service_removed.sh
	test/regression_stale_build_rebuild.sh
	test/regression_mir_boxed_branch_dominance.sh
	test/regression_release_parallel_jobs.sh
	test/regression_native_runtime_portability.sh
	test/regression_ruby_free_frontdoor.sh
	test/regression_native_frontdoor_full_suite.sh
	test/regression_named_jobs_reliability_product_lanes.sh
	test/regression_pooled_actor_message_slab.sh
	test/regression_command_direct_exec.sh
	test/regression_bootstrap_retirement.sh
	test/regression_public_native_c_retired.sh
	test/regression_abi_id_link_gate.sh
	test/regression_llvm_array_borrow_reads.sh
	test/regression_llvm_json_read_borrow.sh
	test/regression_llvm_web_read_borrow.sh
	test/regression_value_semantics_guard.sh
	test/regression_web_dispatch_owned_insert.sh
	test/regression_web_kill_pressure_ceiling.sh
	test/regression_small_object_allocation_ceiling.sh
	test/regression_web_connection_pool.sh
	test/regression_entry_call_elision_guard.sh
	test/regression_statement_position_calls.sh
	test/regression_path_spelling_unit_kind.sh
	test/regression_launcher_spelling_matrix.sh
	test/regression_hey_cache_compiler_build_dir.sh
	test/regression_hey_calibrate.sh
	test/regression_1195_actor_footprint_bound.sh
	test/regression_1196_actor_send_single_clone.sh
	test/regression_tvos_prohibited_apis.sh
	test/regression_metamorphic_comments.sh
	test/regression_frontend_comment_strip.sh

# The value-semantics guard's falsification harness, and the acceptance gate for every I5 (refcount + copy-on-write) stage: kept out of regression-smoke because it TRANSIENTLY appends a probe symbol to runtime/hey_rt_alloc.c, so it must not run concurrently with another build of this tree.
value-semantics-falsification: $(PRODUCT_TOOLS)
	test/regression_value_semantics_falsification.sh

backend-world-smoke: $(SMOKE_PREREQ_TOOLS)
	rm -rf $(BUILD_DIR)/backend-world-smoke
	./bin/subcmds/heyon-backend-world --paths "examples/hello.hey examples/llvm_scalar_smoke.hey specs/language/358_function_branch_returns.hey" --backends llvm --out $(BUILD_DIR)/backend-world-smoke | grep 'winner_by_coverage=' >/dev/null
	./bin/subcmds/heyon-backend-world --paths "examples/hello.hey tools/check_markdown_links.hey test/fixtures/workloads/c10k_actor_ping.hey" --backends llvm --out $(BUILD_DIR)/backend-world-scope-smoke > $(BUILD_DIR)/backend-world-scope-smoke.out
	grep 'backend_scope_summary=language_surface' $(BUILD_DIR)/backend-world-scope-smoke.out >/dev/null
	grep 'backend_scope_summary=development_tooling' $(BUILD_DIR)/backend-world-scope-smoke.out >/dev/null
	grep 'backend_scope_summary=challenge_benchmark' $(BUILD_DIR)/backend-world-scope-smoke.out >/dev/null
	test -s $(BUILD_DIR)/backend-world-smoke/backend-world.tsv
	grep '^examples/hello.hey	llvm	' $(BUILD_DIR)/backend-world-smoke/backend-world.tsv >/dev/null

llvm-build-smoke: $(SMOKE_PREREQ_TOOLS)
	test/run_llvm_build_smoke.sh



llvm-mir-example-world: $(SMOKE_PREREQ_TOOLS)
	./bin/subcmds/heyon-backend-world --paths "$(EXAMPLE_SPECS)" --backends llvm --out $(BUILD_DIR)/llvm-mir-example-world

backend-world-hang-probe-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/subcmds/heyon-backend-world-hang-probe --paths examples/hello.hey --backends llvm --per-row-timeout-seconds 20 --build-timeout-seconds 15 --run-timeout-seconds 5 --out $(BUILD_DIR)/backend-world-hang-probe-smoke | grep 'hang_probe_summary status=ok' >/dev/null


llvm-actor-args-smoke: $(SMOKE_PREREQ_TOOLS)
	test/run_llvm_actor_args_smoke.sh

llvm-expected-error-smoke: $(SMOKE_PREREQ_TOOLS)
	@for spec in specs/language/055_fail_statement.hey specs/language/056_runtime_error_send.hey specs/language/361_spawn_named_negative.hey specs/language/637_supervise_named_negative.hey examples/runtime_error_sub.hey examples/fail_statement.hey examples/runtime_error_send.hey; do \
	  safe=$$(printf '%s' "$$spec" | tr '/.' '__'); \
	  ./bin/heyon build "$$spec" -o $(BUILD_DIR)/llvm-expected-$$safe >/dev/null || { echo "llvm-expected-error-smoke: product build failed: $$spec"; exit 1; }; \
	  if $(BUILD_DIR)/llvm-expected-$$safe >$(BUILD_DIR)/llvm-expected-$$safe.out 2>$(BUILD_DIR)/llvm-expected-$$safe.err; then echo "expected llvm error did not fail: $$spec"; exit 1; fi; \
	  grep 'hey error:' $(BUILD_DIR)/llvm-expected-$$safe.err >/dev/null || { echo "llvm-expected-error-smoke: no hey error: line: $$spec"; exit 1; }; \
	done
	@# RED control: a program that succeeds must not pass as an expected error.
	@./bin/heyon build examples/hello.hey -o $(BUILD_DIR)/llvm-expected-red-hello >/dev/null
	@$(BUILD_DIR)/llvm-expected-red-hello >/dev/null 2>$(BUILD_DIR)/llvm-expected-red-hello.err
	@! grep 'hey error:' $(BUILD_DIR)/llvm-expected-red-hello.err >/dev/null

# Each smoke program is built one by one by the product.
llvm-build-dir-smoke: $(SMOKE_PREREQ_TOOLS)
	rm -rf $(BUILD_DIR)/llvm-build-dir-smoke
	mkdir -p $(BUILD_DIR)/llvm-build-dir-smoke
	./bin/heyon build examples/llvm_scalar_smoke.hey -o $(BUILD_DIR)/llvm-build-dir-smoke/scalar >/dev/null
	./bin/heyon build examples/llvm_runtime_call_smoke.hey -o $(BUILD_DIR)/llvm-build-dir-smoke/runtime_calls >/dev/null
	$(BUILD_DIR)/llvm-build-dir-smoke/scalar | grep -E 'llvm smoke|42' >/dev/null
	$(BUILD_DIR)/llvm-build-dir-smoke/runtime_calls | grep 'alpha beta' >/dev/null
	! $(BUILD_DIR)/llvm-build-dir-smoke/runtime_calls | grep 'alpha gamma' >/dev/null

# The product toolchain owner: its compiler path, its typed link-input record, and its refusal of extra flags.
llvm-toolchain-smoke: $(SMOKE_PREREQ_HEY)
	test -x "$$(command -v "$$(./bin/heyon toolchain --compiler-path)")"
	./bin/heyon toolchain --link-inputs | grep '"schema":"hey-current-link-inputs-v2"' >/dev/null
	! ./bin/heyon toolchain --link-inputs --target x86_64-unknown-linux-gnu >/dev/null 2>&1

dist-product-run-smoke: dist-host
	HEY_DIST_DIR=$(DIST_DIR) HEY_RELEASE_JOBS=$${HEY_RELEASE_JOBS:-2} test/run_release_b_dist_verify.sh


dist-gates: dist-product-run-smoke
selfhost-llvm-emitter-smoke: $(SMOKE_PREREQ_TOOLS)
	test/regression_selfc_llvm_emitter.sh

self-hosted-ir-handoff-smoke: $(SMOKE_PREREQ_TOOLS) $(SMOKE_PREREQ_SELFC)
	rm -f $(BUILD_DIR)/self-hosted-mir-smoke.mir
	./bin/subcmds/heyon-selfc --emit-mir test/fixtures/compiler/ir_scalar_smoke.hey -o $(BUILD_DIR)/self-hosted-mir-smoke.mir >/dev/null
	grep -F 'hey-mir' $(BUILD_DIR)/self-hosted-mir-smoke.mir >/dev/null

# The product is the only compiler: bin/heyon build is the self-hosted driver and its receipt names the route.
backend-selection-smoke: $(SMOKE_PREREQ_TOOLS)
	rm -f $(BUILD_DIR)/hello-backend-default $(BUILD_DIR)/hello-backend-native-c
	./bin/heyon build --receipt examples/hello.hey -o $(BUILD_DIR)/hello-backend-default > $(BUILD_DIR)/hello-backend-default.receipt
	grep -qx 'selfhost_emitter_backend=llvm' $(BUILD_DIR)/hello-backend-default.receipt
	grep -qx 'selfhost_output_backend=llvm' $(BUILD_DIR)/hello-backend-default.receipt
	grep -qx 'selfhost_consumer=hey-llvm-text' $(BUILD_DIR)/hello-backend-default.receipt
	grep -q '^selfhost_hir=hey-hir-' $(BUILD_DIR)/hello-backend-default.receipt
	grep -q '^selfhost_mir=hey-mir-' $(BUILD_DIR)/hello-backend-default.receipt
	$(BUILD_DIR)/hello-backend-default | grep 'Hello, world' >/dev/null
	# RED: there is no backend selector; hey build refuses the option (exit 2) and writes nothing.
	! ./bin/heyon build '--back''end' native-c examples/hello.hey -o $(BUILD_DIR)/hello-backend-native-c >/dev/null 2>&1
	test ! -e $(BUILD_DIR)/hello-backend-native-c
	./bin/heyon test specs/compiler/944_default_north_star_backend_contract.hey

backend-public-surface-smoke: $(SMOKE_PREREQ_HEY)
	./bin/heyon help >/dev/null
	! ./bin/heyon help | grep -- '--r[u]nner' >/dev/null
	! ./bin/heyon build '--run''ner' llvm examples/hello.hey -o $(BUILD_DIR)/backend-public-surface-runner >/dev/null 2>&1
	! grep -R -- '--r[u]nner' README.md docs/developers/00-quick-start.md docs/developers/tutorial.md docs/README.md >/dev/null

package-help:
	@echo 'Useful targets:'
	@echo '  make rebuild   clean build/ and rebuild the Hey toolchain'
	@echo '  make fresh     clean build/ and .hey/ then rebuild the Hey toolchain'
	@echo '  make test      run the fast persistent language/REPL/CLI/doc suite'
	@echo '  make full-test run every persistent language and REPL spec'
	@echo '  make examples  run all example program specs'
	@echo '  make verify    distclean, full-test, rebuild, examples, docs/source zip/regression smokes'
	@echo '  make clean     remove build/'
	@echo '  make distclean remove build/ and compiler cache dirs'
	@echo '  make dist-host build an optimized stripped dist bundle for this machine'
	@echo '  make install-host install the host dist under INSTALL_PREFIX=/usr/local'
	@echo '  make docker-linux build Linux runtime and dev container images'
	@echo '  make docker-linux-test test the Linux container images locally'
	@echo '  make docker-devtools-arm64 build the Linux/arm64 profiling image for Apple Silicon Docker'
	@echo '  ./bootstrap        cold C11 -> Native Hey bootstrap without make'
	@echo '  libexec/test        preferred unified test surface'
	@echo '  libexec/test --release-a source-tree release verification script'
	@echo '  libexec/test --release-b packaged dist verification script'
	@echo '  libexec/test --release-c latest feature/backend mini-spec script'
	@echo '  bin/subcmds/heyon-test    legacy compatibility test helper'
	@echo '  bin/heyon test --all  run language, REPL, and example specs'
	@echo '  make native-full-test run language, REPL, and example specs'
	@echo '  make native-build-smoke build and run product-built (bin/heyon build) native apps'
	@echo '  make regression-smoke run implementation-bug regression checks'
	@echo '  make scheduler-profile-smoke verify independent scheduler cost matrices'
	@echo '  make profile-smoke verify native profiling harness'
	@echo '  make backend-selection-smoke verify selfhost-LLVM/HIR/MIR/LLVM is the default'
	@echo '  bin/subcmds/heyon-profile-native profile one native-built Hey program'
	@echo '  libexec/hey-zip-source create a source handoff zip and continuation prompt'
	@echo '  make learning-portal-smoke verify static browser runtime and docs integration'
	@echo '  make source-zip-smoke verify source handoff zip excludes generated cruft'
	@echo '  make version-smoke verify stdlib/Version.hey is the single source of active version truth'

# `make test` runs the fast persistent suite. Use `make full-test` before releases.
# Smoke tests exercise the current product, never an older launcher left in build/.
# Compiler design and idiomatic Hey coaching are audited via `hey_advisor` and `hey-coach`.
test: $(PRODUCT_TOOLS)
	sh test/gate_make_no_stage0.sh
	sh test/gate_zero_legacy_brand.sh
	sh test/gate_zero_pii.sh
	ruby test/gate_license_boundary.rb
	ruby test/gate_zero_cruft_architecture.rb
	ruby test/gate_cruft_classification.rb
	./test/gate_cruft_ratchet.sh
	ruby test/run_cache_security_and_latency_test.rb
	ruby test/gate_interpreter_mode_before_file.rb
	sh test/gate_package_test_red_control.sh
	sh test/regression_hey_packager.sh
	sh test/gate_hey_toolchain_routes.sh
	sh test/gate_stdlib_import_root.sh
	sh test/gate_checked_stdout_write.sh
	bash test/gate_native_link_libs_single_source.sh
	sh test/gate_product_dead_strip.sh
	sh test/gate_darwin_thinlto_native_v2_exports.sh
	sh test/regression_extern_arg_type_mismatch.sh
	sh test/regression_text_case_borrowed_field.sh
	sh test/gate_archive_packages_build_product.sh
	ruby test/test_c_backend_corpus_nonvacuous.rb
	ruby test/check_llvm_parity.rb
	ruby test/check_llvm_header_abi.rb
	ruby test/check_llvm_intrinsic_abi.rb
	ruby -E UTF-8 test/stage_equivalence_harness_test.rb
	sh test/gate_version_surface_agreement.sh
	# runtime/hey_abi_id.h covers every runtime export signature: adding, removing or re-signing one must change it.
	./bin/heyon tools/hey_abi_id.hey --verify
	ruby test/gate_abi_id_covers_exports.rb
	# The committed C seed is written for this runtime ABI: its manifest and every unit name runtime/hey_abi_id.h's id.
	ruby test/gate_seed_single_unit.rb
	ruby test/gate_seed_phase_receipts.rb
	ruby test/gate_seed_checkout_environment.rb
	ruby test/gate_seed_abi_current.rb $(SEED_DIR)
	ruby test/gate_resolver_binary_cache_identity.rb
	bash test/gate_list_plus_concatenates.sh
	ruby test/gate_typed_host_exports.rb
	ruby test/gate_host_export_parameter_adaptation.rb
	bash test/gate_mobile_host_exports.sh
	sh test/module_wrapper_str_return.sh
	sh test/regression_array_element_param_chain_typing.sh
	bash test/regression_three_lane_reporting.sh
	sh test/gate_stdlib_three_lanes.sh
	ruby test/gate_native_type_result.rb
	ruby test/gate_native_string_conversion.rb
	ruby test/gate_native_type_source_matrix.rb
	sh test/gate_repl_eval_structured_inputs.sh
	sh test/gate_interactive_hey_repl.sh
	sh test/gate_v011_missing_program_and_sdk_ux.sh
	sh test/gate_v012_heyon_cli_and_extensions.sh
	sh test/gate_v013_hey_native_and_env.sh
	./bin/heyon tools/string_length_ratchet.hey --check
	bash test/gate_string_length_stored.sh
	./bin/heyon test/minispec/supervision_expression_children_spec.hey
	sh test/regression_boxed_boolean_false_truthy.sh
	ruby test/warn_boxed_and_narrowing_test.rb
	ruby test/optional_pkg_import_and_lock_trim_test.rb
	ruby test/sds_cow_and_heystr_fastpath_test.rb
	ruby test/record_shape_ic_test.rb
	ruby test/native_compiler_test_drivers_test.rb
	ruby test/real_ir_graph_fixture_opcodes_test.rb
	ruby test/real_ir_ownership_and_regions_test.rb
	ruby test/driver_single_pipeline_cutover_test.rb
	ruby test/zero_shell_driver_test.rb
	sh test/gate_citation_ratchet.sh
	./libexec/test

# The actor gates on the structured route; their declared prerequisites are the product tools and the product pipeline.
test-actor-gates: $(PRODUCT_TOOLS)
	sh test/gate_actor_pool_default.sh
	sh test/gate_actor_footprint.sh
	sh test/gate_supervised_actor_pooled.sh
	sh test/gate_interpreted_actor_pooled.sh
	sh test/gate_actor_record_reclaimed.sh
	sh test/gate_v011_actor_netpoller_and_fibers.sh
	PIPELINE=$(abspath $(SELFC_PIPELINE_PRODUCT)) ruby test/gate_actor_differential_route.rb

full-test:
	./libexec/test --full

examples: example-specs

verify:
	$(MAKE) distclean
	$(MAKE) full-test
	$(MAKE) rebuild
	$(MAKE) examples
	$(MAKE) native-full-test
	$(MAKE) native-build-smoke
	$(MAKE) actor-capacity-smoke
	$(MAKE) profile-smoke
	$(MAKE) docs-smoke
	$(MAKE) docs-layout-smoke
	$(MAKE) doc-site-canonical-smoke
	$(MAKE) doc-notation-smoke
	$(MAKE) conformance-smoke
	$(MAKE) compiler-contract-smoke
	$(MAKE) source-zip-smoke
	$(MAKE) version-smoke
	$(MAKE) backend-selection-smoke
	$(MAKE) backend-public-surface-smoke
	$(MAKE) regression-smoke

ci: test

# Docker targets are opt-in because CI/build environments may not have a Docker daemon; they build Linux images installing Hey under /opt/hey and exposing commands from /usr/bin.
docker-linux-runtime:
	$(DOCKER) build -f docker/linux/alpine/Dockerfile --target runtime -t $(DOCKER_IMAGE) .

docker-linux-dev:
	$(DOCKER) build -f docker/linux/alpine/Dockerfile --target dev -t $(DOCKER_DEV_IMAGE) .

docker-linux: docker-linux-runtime docker-linux-dev

docker-linux-test: docker-linux
	$(DOCKER) run --rm $(DOCKER_IMAGE) --version | grep '$(VERSION)' >/dev/null
	$(DOCKER) run --rm --entrypoint sh $(DOCKER_IMAGE) -lc 'command -v hey' >/dev/null
	$(DOCKER) run --rm $(DOCKER_DEV_IMAGE) sh -lc 'hey test /opt/hey/examples/hello.hey' | grep 'PASS: hello world' >/dev/null
	$(DOCKER) run --rm $(DOCKER_DEV_IMAGE) sh -lc 'hey build /opt/hey/examples/hello.hey -o /tmp/hello && /tmp/hello' | grep 'Hello, world' >/dev/null

# Developer/profiling image. On an M3 Mac, linux/arm64 runs natively inside Docker Desktop/Rancher Desktop.
docker-devtools:
	$(DOCKER) build -f docker/linux/devtools/Dockerfile -t $(DOCKER_DEVTOOLS_IMAGE) .

docker-devtools-arm64:
	$(DOCKER) build --platform $(DOCKER_DEVTOOLS_PLATFORM) -f docker/linux/devtools/Dockerfile -t $(DOCKER_DEVTOOLS_IMAGE)-arm64 .

docker-devtools-test: docker-devtools
	$(DOCKER) run --rm $(DOCKER_DEVTOOLS_IMAGE) bash -lc 'hey --version && command -v valgrind && command -v hyperfine' >/dev/null

# Two separate distributions: `make dist-app RUN_APP=<program>` stages
# one compiled program as its native binary with NOTHING that can compile Hey (test/gate_run_bundle_no_compiler.sh);
# `make dist` / `make dist-sdk-host` stages the compiler SDK, a separate install.
dist: dist-host
.PHONY: dist-app

# Production artifacts carry no compiler (Maintainer).
.PHONY: production-no-compiler
production-no-compiler: $(BUILD_DIR)/hey-selfc $(BUILD_DIR)/hey-toolchain $(DEBUG_RUNTIME_OBJ)
	sh test/gate_run_bundle_no_compiler.sh
	sh test/gate_runtime_no_compiler.sh $(DEBUG_RUNTIME_OBJ)

dist-app: dist-run-host

# Build the compiler SDK for the current machine; HEY_SDK_TOOLCHAIN_ROOT may point at a relocatable tree containing bin/clang and its linker/resources.
dist-host: dist-sdk-host

dist-sdk-host: release-build
	$(RELEASE_BUILD_DIR)/heyon tools/hey_dist_stage.hey --kind sdk --dest $(DIST_DIR) --bootstrap $(RELEASE_TOOLCHAIN) --pipeline $(RELEASE_BUILD_DIR)/hey-selfc-pipeline-product --hey $(RELEASE_BUILD_DIR)/heyon --driver $(RELEASE_BUILD_DIR)/hey-driver --hey-full $(RELEASE_BUILD_DIR)/hey-full --repl $(RELEASE_BUILD_DIR)/hey-repl --selfc $(RELEASE_BUILD_DIR)/hey-selfc --resolver $(RELEASE_SELFC_RESOLVER) --package $(RELEASE_BUILD_DIR)/hey-package --runtime-object $(RELEASE_RUNTIME_OBJ) --target $(DIST_PLATFORM) $(if $(HEY_SDK_TOOLCHAIN_ROOT),--toolchain-root $(HEY_SDK_TOOLCHAIN_ROOT),) $(if $(HEY_SDK_SYSROOT_ROOT),--sysroot-root $(HEY_SDK_SYSROOT_ROOT),) $(if $(HEY_SDK_NATIVE_ROOT),--native-root $(HEY_SDK_NATIVE_ROOT),)

$(BUILD_DIR)/hey-lsp: $(PRODUCT_TOOLS) tools/hey_lsp.hey
	./bin/heyon build --release tools/hey_lsp.hey -o $@

$(BUILD_DIR)/hey-fix: $(PRODUCT_TOOLS) tools/hey_fix.hey
	./bin/heyon build --release tools/hey_fix.hey -o $@

$(BUILD_DIR)/hey-rebrand: $(PRODUCT_TOOLS) tools/hey_rebrand.hey tools/hey_brand_common.hey
	./bin/heyon build --release tools/hey_rebrand.hey -o $@

$(BUILD_DIR)/hey-explain: $(PRODUCT_TOOLS) tools/hey_explain.hey
	./bin/heyon build --release tools/hey_explain.hey -o $@

$(BUILD_DIR)/hey-audit: $(PRODUCT_TOOLS) tools/hey_audit.hey
	./bin/heyon build --release tools/hey_audit.hey -o $@

$(BUILD_DIR)/hey-native-gen: $(PRODUCT_TOOLS) tools/hey_native_generate.hey
	./bin/heyon build --release tools/hey_native_generate.hey -o $@

$(BUILD_DIR)/hey-verify: $(PRODUCT_TOOLS) tools/hey_verify.hey
	./bin/heyon build --release tools/hey_verify.hey -o $@

$(BUILD_DIR)/hey-prove: $(PRODUCT_TOOLS) tools/hey_prove.hey
	./bin/heyon build --release tools/hey_prove.hey -o $@

$(BUILD_DIR)/hey-protocol-check: $(PRODUCT_TOOLS) tools/hey_protocol_check.hey
	./bin/heyon build --release tools/hey_protocol_check.hey -o $@

$(BUILD_DIR)/hey-harden: $(PRODUCT_TOOLS) tools/hey_harden.hey
	./bin/heyon build --release tools/hey_harden.hey -o $@

# Slim hermetic Heyon codegen SDK (opt + llc + lld + prebuilt -O3 -DNDEBUG libhey_rt.a + ThinLTO bitcode archive + clean-room stubs; zero clang).
dist-sdk-slim: $(PRODUCT_TOOLS) $(BUILD_DIR)/hey-toolchain $(BUILD_DIR)/hey-resolve $(BUILD_DIR)/hey-lsp $(BUILD_DIR)/hey-fix $(BUILD_DIR)/hey-rebrand $(BUILD_DIR)/hey-explain $(BUILD_DIR)/hey-audit $(BUILD_DIR)/hey-native-gen $(BUILD_DIR)/hey-verify $(BUILD_DIR)/hey-prove $(BUILD_DIR)/hey-protocol-check $(BUILD_DIR)/hey-harden $(RELEASE_RUNTIME_ARCHIVE) $(RELEASE_THINLTO_ARCHIVE) $(RELEASE_THINLTO_META)
	$(BUILD_DIR)/heyon tools/hey_codegen_sdk.hey --target $(DIST_PLATFORM) --dest $(SLIM_DIST_DIR) --runtime-archive $(RELEASE_RUNTIME_ARCHIVE) --thinlto-archive $(RELEASE_THINLTO_ARCHIVE) --out-archive $(SLIM_DIST_DIR).tar.gz

# Require a target-contained SDK: compiler tools/resources, target sysroot, and relocatable native libraries are supplied as explicit trees.
dist-sdk-host-contained:
	@test -n "$(HEY_SDK_TOOLCHAIN_ROOT)" || { echo "HEY_SDK_TOOLCHAIN_ROOT is required" >&2; exit 2; }
	@test -n "$(HEY_SDK_SYSROOT_ROOT)" || { echo "HEY_SDK_SYSROOT_ROOT is required" >&2; exit 2; }
	@test -n "$(HEY_SDK_NATIVE_ROOT)" || { echo "HEY_SDK_NATIVE_ROOT is required" >&2; exit 2; }
	$(MAKE) --no-print-directory dist-sdk-host \
		HEY_SDK_TOOLCHAIN_ROOT="$(HEY_SDK_TOOLCHAIN_ROOT)" \
		HEY_SDK_SYSROOT_ROOT="$(HEY_SDK_SYSROOT_ROOT)" \
		HEY_SDK_NATIVE_ROOT="$(HEY_SDK_NATIVE_ROOT)"

# Stage one already-compiled application without any compiler. Example: make dist-run-host RUN_APP=build/my-app RUN_APP_NAME=my-app
dist-run-host:
	@test -n "$(RUN_APP)" || { echo "RUN_APP is required" >&2; exit 2; }
	$(BUILD_DIR)/heyon tools/hey_dist_stage.hey --kind run --dest $(RUN_BUNDLE_DIR) --app $(RUN_APP) $(if $(RUN_APP_NAME),--name $(RUN_APP_NAME),) --target $(DIST_PLATFORM) $(if $(HEY_RUN_NATIVE_ROOT),--native-root $(HEY_RUN_NATIVE_ROOT),)

install-host: dist-host
	mkdir -p $(DESTDIR)$(INSTALL_PREFIX)/lib/hey $(DESTDIR)$(INSTALL_PREFIX)/bin
	rm -rf $(DESTDIR)$(INSTALL_PREFIX)/lib/hey/$(notdir $(DIST_DIR))
	cp -R $(DIST_DIR) $(DESTDIR)$(INSTALL_PREFIX)/lib/hey/$(notdir $(DIST_DIR))
	ln -sf ../lib/hey/$(notdir $(DIST_DIR))/bin/heyon $(DESTDIR)$(INSTALL_PREFIX)/bin/heyon
	ln -sf ../lib/hey/$(notdir $(DIST_DIR))/bin/heyon-selfc $(DESTDIR)$(INSTALL_PREFIX)/bin/heyon-selfc
	ln -sf ../lib/hey/$(notdir $(DIST_DIR))/bin/heyon-package $(DESTDIR)$(INSTALL_PREFIX)/bin/heyon-package
	printf "installed $(notdir $(DIST_DIR)) under $(DESTDIR)$(INSTALL_PREFIX)\n"

install-dist: install-host

uninstall-host:
	rm -f $(DESTDIR)$(INSTALL_PREFIX)/bin/heyon $(DESTDIR)$(INSTALL_PREFIX)/bin/heyon-selfc $(DESTDIR)$(INSTALL_PREFIX)/bin/heyon-package
	rm -rf $(DESTDIR)$(INSTALL_PREFIX)/lib/hey/$(notdir $(DIST_DIR))
	printf "removed $(notdir $(DIST_DIR)) from $(DESTDIR)$(INSTALL_PREFIX)\n"

dist-linux-x64: release-build
	@if [ "$(DIST_PLATFORM)" != "linux-x64" ]; then echo "dist-linux-x64 requires a linux-x64 build host or cross compiler"; exit 2; fi
	$(RELEASE_BUILD_DIR)/heyon tools/hey_dist_stage.hey --dest $(LINUX_X64_DIST_DIR) --bootstrap $(RELEASE_TOOLCHAIN) --pipeline $(RELEASE_BUILD_DIR)/hey-selfc-pipeline-product --hey $(RELEASE_BUILD_DIR)/heyon --driver $(RELEASE_BUILD_DIR)/hey-driver --hey-full $(RELEASE_BUILD_DIR)/hey-full --repl $(RELEASE_BUILD_DIR)/hey-repl --selfc $(RELEASE_BUILD_DIR)/hey-selfc --resolver $(RELEASE_SELFC_RESOLVER) --package $(RELEASE_BUILD_DIR)/hey-package --runtime-object $(RELEASE_RUNTIME_OBJ) --target linux-x64 $(if $(HEY_SDK_TOOLCHAIN_ROOT),--toolchain-root $(HEY_SDK_TOOLCHAIN_ROOT),) $(if $(HEY_SDK_SYSROOT_ROOT),--sysroot-root $(HEY_SDK_SYSROOT_ROOT),) $(if $(HEY_SDK_NATIVE_ROOT),--native-root $(HEY_SDK_NATIVE_ROOT),)

dist-darwin-arm64: release-build
	@if [ "$(DIST_PLATFORM)" != "darwin-arm64" ]; then echo "dist-darwin-arm64 requires an Apple Silicon macOS build host or cross compiler"; exit 2; fi
	$(RELEASE_BUILD_DIR)/heyon tools/hey_dist_stage.hey --dest $(DARWIN_ARM64_DIST_DIR) --bootstrap $(RELEASE_TOOLCHAIN) --pipeline $(RELEASE_BUILD_DIR)/hey-selfc-pipeline-product --hey $(RELEASE_BUILD_DIR)/heyon --driver $(RELEASE_BUILD_DIR)/hey-driver --hey-full $(RELEASE_BUILD_DIR)/hey-full --repl $(RELEASE_BUILD_DIR)/hey-repl --selfc $(RELEASE_BUILD_DIR)/hey-selfc --resolver $(RELEASE_SELFC_RESOLVER) --package $(RELEASE_BUILD_DIR)/hey-package --runtime-object $(RELEASE_RUNTIME_OBJ) --target darwin-arm64 $(if $(HEY_SDK_TOOLCHAIN_ROOT),--toolchain-root $(HEY_SDK_TOOLCHAIN_ROOT),) $(if $(HEY_SDK_SYSROOT_ROOT),--sysroot-root $(HEY_SDK_SYSROOT_ROOT),) $(if $(HEY_SDK_NATIVE_ROOT),--native-root $(HEY_SDK_NATIVE_ROOT),)

.PHONY: llvm-v205-unsupported-closure
llvm-v205-unsupported-closure: $(PRODUCT_TOOLS)
	HEY_LLVM_UNSUPPORTED_JOBS=$${HEY_LLVM_UNSUPPORTED_JOBS:-4} test/run_llvm_v205_unsupported_build_closure.sh

windows-cross-verify: $(PRODUCT_TOOLS)
	test/run_windows_cross_verify.sh

windows-native-receipt:
	@echo "Build the transferable Windows test bundle:"
	@echo "  ./bin/heyon windows bundle --out build/hey-windows-native-test.zip"
	@echo "On Windows, extract it and double-click RUN-WINDOWS-TEST.cmd"

windows-test-bundle: $(PRODUCT_TOOLS)
	./bin/heyon windows bundle --out build/hey-windows-native-test.zip
	test/regression_windows_native_test_bundle.sh

.PHONY: bootstrap-boundary-check test-behavioral-gates stage-equivalence-diagnostic stage-equivalence-harness-test
bootstrap-boundary-check: $(BUILD_DIR)/hey-selfc
	sh test/gate_selfhost_seed_pipeline_no_sidecar.sh

test-behavioral-gates: $(PRODUCT_TOOLS)
	sh test/regression_rc_field_assert.sh
	bash test/gate_flat_memory_web_handler.sh
	sh test/gate_ownership_memory_bounded.sh
	bash test/gate_actor_box_leak.sh
	bash test/gate_tail_loop_forward_no_leak.sh
	BUILD_DIR=$(abspath $(BUILD_DIR))/gate-box-temporary-release bash test/gate_box_temporary_release.sh
	BUILD_DIR=$(abspath $(BUILD_DIR))/gate-regions-corpus bash test/gate_regions_corpus.sh
	HEY_WEB_BOUND_CAPTURE_WORK=$(abspath $(BUILD_DIR))/gate-web-bound-capture bash test/gate_web_bound_capture_isolation.sh
	HEY_WEB_BOUND_RESOURCE_WORK=$(abspath $(BUILD_DIR))/gate-web-bound-resource bash test/gate_web_bound_resource_isolation.sh
	bash test/gate_web_handler_errors.sh
	BUILD_DIR=$(abspath $(BUILD_DIR))/gate-actor-failure-containment bash test/gate_actor_failure_containment.sh
	@if [ "$$(uname -s)" = Darwin ]; then \
		BUILD_DIR=$(abspath $(BUILD_DIR))/gate-value-boundary-sanitiser sh test/gate_value_boundary_sanitiser.sh; \
	fi

.PHONY: seed-fixed-point-gate test-release-feature-gates
seed-fixed-point-gate: $(BOOTSTRAP_BIN) $(HEY_BOOTSTRAP) $(BUILD_DIR)/hey-toolchain
	@OUT=$$(mktemp -d "$${TMPDIR:-/tmp}/gate-seed-fp.XXXXXX"); \
	  SEED=$(SEED_DIR) OUT="$$OUT" HEYC=$(BUILD_DIR)/hey-toolchain ruby test/gate_seed_fixed_point.rb; \
	  rc=$$?; rm -rf "$$OUT"; exit $$rc

# L-REL-105: All feature & architectural gates wired into release verification (zero unwired gate_*.{sh,rb}).
test-release-feature-gates: $(PRODUCT_TOOLS)
	ruby test/gate_canonical_checked_returns.rb
	bash test/gate_dockerignore_allowlist.sh
	sh test/gate_ehy_template_not_constant.sh
	sh test/gate_module_cache_invalidation.sh
	sh test/gate_repl_jit_aot_parity.sh
	@OUT=$$(mktemp -d "$${TMPDIR:-/tmp}/gate-sdk-tpa.XXXXXX"); \
	  HEYC=$(BUILD_DIR)/hey-toolchain OUT="$$OUT" ruby test/gate_sdk_target_profile_archive.rb; \
	  rc=$$?; rm -rf "$$OUT"; exit $$rc
	@OUT=$$(mktemp -d "$${TMPDIR:-/tmp}/gate-user-ann.XXXXXX"); \
	  PIPELINE=$(SELFC_PIPELINE_PRODUCT) HEYC=$(BUILD_DIR)/hey-toolchain OUT="$$OUT" ruby test/gate_user_annotations_refused.rb; \
	  rc=$$?; rm -rf "$$OUT"; exit $$rc

# L-REL-105 pt 2: All live regression_*.{sh,rb} scripts wired into release verification
# (zero unwired regressions, no TSV allowlist). Slowest scripts are scheduled first so
# bounded parallel execution finishes in the time of the longest single script.
WIRED_REGRESSION_SCRIPTS := \
	test/regression_candidate_names_resolver.sh \
	test/regression_source_archive_installer_inventory.sh \
	test/regression_agent60_final_syntax_schema.sh \
	test/regression_package_root_constraints.sh \
	test/regression_web_relative_thresholds.sh \
	test/regression_spec_observability.sh \
	test/regression_bytes_from_integers.sh \
	test/regression_rc_cow_ab.sh \
	test/regression_jobs_dynamic_journal_path_llvm.sh \
	test/regression_callable_product_lanes.sh \
	test/regression_tls_product_lanes.sh \
	test/regression_web_sigpipe_and_eagain.sh \
	test/regression_v0110_web_slab_and_tls_sigpipe.sh \
	test/regression_web_binary_response_body.sh \
	test/regression_jsonl_comparator_sort.sh \
	test/regression_predicate_query_surface.sh \
	test/regression_llvm_text_primitives.sh \
	test/regression_json_shortest_roundtrip_floats.sh \
	test/regression_runtime_object_compiler_identity_portability.sh \
	test/regression_value_clone_thresholds.sh \
	test/regression_web_access_log.sh \
	test/regression_web_response_facade.sh \
	test/regression_builtin_module_surface.sh \
	test/regression_reflection_exposure_forms.sh \
	test/regression_put_runtime_key_dispatch.sh \
	test/regression_runtime_object_cache_content_identity.sh \
	test/regression_web_serve_secure_health.sh \
	test/regression_http_download.sh \
	test/regression_bool_param_let_map_field_arg.sh \
	test/regression_runtime_node_transport_link.sh \
	test/regression_function_table_overflow.sh \
	test/regression_hermetic_env_guard.sh \
	test/regression_boxed_property_param_llvm.sh \
	test/regression_typed_boolean_serialization.sh \
	test/regression_boxed_relational_compare_llvm.sh \
	test/regression_take_indexed_store.sh \
	test/regression_async_reactor_product_lanes.sh \
	test/regression_lexical_module_shadowing.sh \
	test/regression_http_utf8_split.sh \
	test/regression_tls_server_accept.sh \
	test/regression_harness_integrity.sh \
	test/regression_counted_loop_array_tally.sh \
	test/regression_crypto_password_kdfs.sh \
	test/regression_agent00_runtime_link_closure.sh \
	test/regression_live_network_io_product_lanes.sh \
	test/regression_cli_runtime_argv.sh \
	test/regression_package_index_llvm.sh \
	test/regression_int_min_div_mod_overflow.sh \
	test/regression_unified_io_product_lanes.sh \
	test/regression_extern_boxed_comparison.sh \
	test/regression_llvm_spread_positions.sh \
	test/regression_hey_native_cache_dispatch.sh \
	test/regression_crypto_argon2id_kdf.sh \
	test/regression_delete_runtime_abi.sh \
	test/regression_vendor_parallel_jobs.sh \
	test/regression_selfc_actor_warn_boxed.sh \
	test/regression_sha256_file_streaming.sh \
	test/regression_challenge_cli_unrelated_cwd.sh \
	test/regression_boxed_key_has_renders_bool.sh \
	test/regression_package_install_lock_v2.sh \
	test/regression_recursion_mark_nesting.sh \
	test/regression_repl_history_up_arrow.sh \
	test/regression_version_lib_checker.sh \
	test/regression_function_return_cleanup.sh \
	test/regression_string_array_element_selfc_build.sh \
	test/regression_selfc_warn_boxed_concat.sh \
	test/regression_heredoc_deep_single_quote_selfc.sh \
	test/regression_htgz_env_namespace.sh \
	test/regression_stdlib_archive_self_contained.sh \
	test/regression_crypto_pbkdf2_portable.sh \
	test/regression_package_verified_install.sh \
	test/regression_module_closure_manifest.sh \
	test/regression_repl_persistent_history.sh \
	test/regression_string_relational_llvm.sh \
	test/regression_ergonomic_strings_and_negation.sh \
	test/regression_htgz_run_local_script.sh \
	test/regression_interactive_shell_handoff.sh \
	test/regression_hey_installer_env_namespace.sh \
	test/regression_installed_heyon_cache.sh \
	test/regression_hey_run_canonical_source_dependencies.sh \
	test/regression_htgz_env_isolation.sh \
	test/regression_interpreter_while_contained_condition_cleanup.sh \
	test/regression_l8_product_matrix_capability_coverage.sh \
	test/regression_literal_carrier_take_shape.sh \
	test/regression_v017_json_tensor_bytes.sh \
	test/regression_flat_record_arrays.sh \
	test/regression_unboxed_result_multi_return.sh

test-wired-regressions: $(SMOKE_PREREQ_TOOLS)
	@if [ ! -x bin/heyon-install ]; then \
		if [ -x "$(BUILD_DIR)/hey-install" ]; then cp -f "$(BUILD_DIR)/hey-install" bin/heyon-install; else $(MAKE) all; fi; \
	fi
	@ruby -e ' \
		require "open3"; require "fileutils"; \
		scripts = ARGV; \
		jobs = Integer(ENV["HEY_REGRESSION_JOBS"] || ENV["HEY_RELEASE_JOBS"] || "8", 10); \
		jobs = 1 if jobs < 1; \
		log_dir = File.join("$(BUILD_DIR)", "wired-regressions"); \
		FileUtils.rm_rf(log_dir); FileUtils.mkdir_p(log_dir); \
		queue = Queue.new; scripts.each { |s| queue << s }; \
		mu = Mutex.new; passed = 0; failed = []; \
		t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC); \
		workers = Array.new([jobs, scripts.length].min) do \
			Thread.new do \
				while (script = (queue.pop(true) rescue nil)) do \
					st = Process.clock_gettime(Process::CLOCK_MONOTONIC); \
					out, status = Open3.capture2e(script); \
					dt = Process.clock_gettime(Process::CLOCK_MONOTONIC) - st; \
					File.write(File.join(log_dir, File.basename(script) + ".log"), out); \
					mu.synchronize do \
						if status.success? then \
							passed += 1; \
							printf("PASS %6.1fs  %s\n", dt, script); \
						else \
							failed << [script, status.exitstatus || status.termsig, out]; \
							printf("FAIL %6.1fs  %s (rc=%s)\n", dt, script, status.exitstatus || status.termsig); \
						end; \
						$$stdout.flush; \
					end; \
				end; \
			end; \
		end; \
		workers.each(&:join); \
		wall = Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0; \
		printf("test-wired-regressions: passed=%d failed=%d total=%d jobs=%d wall=%.1fs\n", passed, failed.length, scripts.length, jobs, wall); \
		unless failed.empty?; \
			failed.each do |script, rc, out| \
				warn "=== FAIL #{script} (rc=#{rc}) ==="; \
				warn out.lines.last(30).join; \
			end; \
			exit 1; \
		end' $(WIRED_REGRESSION_SCRIPTS)

# Platform-gated and full release-build regressions (explicit host conditionals; no TSV allowlist).
test-platform-regressions: $(SMOKE_PREREQ_TOOLS)
	@if [ "$$(uname -s)" = Linux ]; then \
		test/regression_cgroup_v2_walkup.sh && \
		test/regression_linux_target_archive_release.sh; \
	elif [ "$$(uname -s)" = Darwin ] && [ "$$(uname -m)" = arm64 ]; then \
		test/regression_darwin_target_archive_release.sh; \
	fi
	test/regression_platform_crypto_seam.sh
	test/regression_nested_release_build_dir.sh

# Opt-in diagnostic probes that are explicitly WATCHED RED / KNOWN RED (never gated green in CI).
test-watched-red: $(SMOKE_PREREQ_TOOLS)
	test/regression_l6_llvm_carried_body_families.sh || true
	test/regression_llvm_find_boxed_int_coercion.sh || true
	test/regression_llvm_nil_coercion_divergence.sh || true

.PHONY: examples-three-lanes-gate reproducible-checkouts-gate
examples-three-lanes-gate: $(PRODUCT_TOOLS)
	bash test/gate_examples_three_lanes.sh

reproducible-checkouts-gate: $(PRODUCT_TOOLS)
	bash test/gate_reproducible_checkouts.sh

stage-equivalence-diagnostic:
	ruby -E UTF-8 test/gate_stage_equivalence.rb

stage-equivalence-harness-test:
	ruby -E UTF-8 test/stage_equivalence_harness_test.rb
