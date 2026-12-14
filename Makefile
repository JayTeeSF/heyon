# SPDX-License-Identifier: MPL-2.0
CC ?= cc
# PARALLELISM: a plain `make` (or `make all`, `make scratch`) with no -j uses every core. The self-host
# chain (jyt-selfc -> jyt-resolve -> product pipeline -> jyt-full) is serial by
# construction, so more jobs only overlap the C objects and the C seed units -- the same overlap -j4
# already had. Other goals keep make's serial default, because several of them (`rebuild: clean all`,
# `fresh: distclean all`, the test aggregates) list prerequisites that must run in order.
# JYT_MAKE_JOBS=1 gives a serial build.
JYT_MAKE_JOBS ?= $(or $(JYT_BUILD_JOBS),$(shell getconf _NPROCESSORS_ONLN 2>/dev/null || nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4))
JYT_PARALLEL_GOALS := all scratch
ifeq ($(filter-out $(JYT_PARALLEL_GOALS),$(or $(MAKECMDGOALS),all)),)
ifeq ($(filter -j% j% --jobserver%,$(MAKEFLAGS)),)
MAKEFLAGS += -j$(JYT_MAKE_JOBS)
endif
endif
JYT_DEBUG_CFLAGS ?= -O0 -g -Wall -Wextra -Werror -std=c11 -pthread
JYT_RELEASE_CFLAGS ?= -O3 -DNDEBUG -Wall -Wextra -Werror -std=c11 -pthread
JYT_CFLAGS ?= $(JYT_DEBUG_CFLAGS)
# Reproducible objects: debug info and __FILE__ name sources relative to the checkout, so two checkouts of one commit build
# byte-identical jyt-compile and runtime objects -- producer bytes are build-cache key terms (test/gate_reproducible_checkouts.sh).
JYT_REPRODUCIBLE_CFLAGS := -ffile-prefix-map=$(abspath .)=.
override JYT_CFLAGS += $(JYT_REPRODUCIBLE_CFLAGS)
override JYT_RELEASE_CFLAGS += $(JYT_REPRODUCIBLE_CFLAGS)
BUILD_DIR := build
RELEASE_BUILD_DIR ?= $(BUILD_DIR)/release-$(shell uname -s)-$(shell uname -m)
RELEASE_BUILD_STAMP := $(RELEASE_BUILD_DIR)/.dir
BUILD_STAMP := $(BUILD_DIR)/.dir
DEBUG_RUNTIME_OBJ := $(BUILD_DIR)/jyt_runtime.o
DEBUG_RUNTIME_ARCHIVE := $(BUILD_DIR)/libjyt_rt.a
RELEASE_RUNTIME_ARCHIVE := $(BUILD_DIR)/libjyt_rt_release.a
RELEASE_THINLTO_ARCHIVE := $(BUILD_DIR)/libjyt_rt_thinlto.a
RELEASE_THINLTO_META := $(BUILD_DIR)/libjyt_rt_thinlto.a.meta
JYT_LLVM_BIN_DIR := $(firstword $(wildcard /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin))
JYT_THINLTO_CC ?= $(if $(and $(JYT_LLVM_BIN_DIR),$(wildcard $(JYT_LLVM_BIN_DIR)/clang)),$(JYT_LLVM_BIN_DIR)/clang,$(CC))
JYT_THINLTO_AR ?= $(if $(and $(JYT_LLVM_BIN_DIR),$(wildcard $(JYT_LLVM_BIN_DIR)/llvm-ar)),$(JYT_LLVM_BIN_DIR)/llvm-ar,$(or $(shell command -v llvm-ar 2>/dev/null),ar))
DEBUG_HEY_RUN_FAST_OBJ := $(BUILD_DIR)/jyt_run_fast.o
DEBUG_HEY_CLI_DRIVER_OBJ := $(BUILD_DIR)/jyt_cli_driver.o
RELEASE_RUNTIME_OBJ := $(RELEASE_BUILD_DIR)/jyt_runtime.o
RELEASE_SELFC_RESOLVER := $(RELEASE_BUILD_DIR)/jyt-resolve
VERSION := $(shell ./bin/subcmds/jayotee-version current)
JYT_VERSION_DEFINE := -DJYT_VERSION=\"$(VERSION)\"
DOCKER ?= docker
DOCKER_IMAGE ?= hey:$(VERSION)
DOCKER_DEV_IMAGE ?= hey-dev:$(VERSION)
DOCKER_DEVTOOLS_IMAGE ?= hey-devtools:$(VERSION)
DOCKER_DEVTOOLS_PLATFORM ?= linux/arm64
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)
ifeq ($(UNAME_S),Darwin)
HOST_OS := darwin
else ifeq ($(UNAME_S),Linux)
HOST_OS := linux
else
HOST_OS := unknown
endif
# Runtime objects linked into apps: one section per function and datum, so an app link that dead-strips keeps only what it reaches (ELF --gc-sections needs this; Mach-O already splits by symbol).
JYT_RUNTIME_SECTION_CFLAGS := -ffunction-sections -fdata-sections
# The gates' build (build/ and the sanitizer builds) carries the runtime falsification hooks and the counters they move; the release build that ships never does.
JYT_TEST_HOOKS_CFLAGS := -DJYT_RUNTIME_TEST_HOOKS=1
ifeq ($(UNAME_S),Darwin)
JYT_OPENSSL_DIR ?= $(or $(JYT_OPENSSL_PREFIX),$(patsubst %/include/openssl/ssl.h,%,$(firstword $(wildcard /opt/homebrew/opt/openssl@3/include/openssl/ssl.h /usr/local/opt/openssl@3/include/openssl/ssl.h /opt/local/include/openssl/ssl.h))))
ifneq ($(JYT_OPENSSL_DIR),)
JYT_TLS_CFLAGS ?= -I$(JYT_OPENSSL_DIR)/include
JYT_TLS_LIBS ?= -L$(JYT_OPENSSL_DIR)/lib -Wl,-rpath,$(JYT_OPENSSL_DIR)/lib -Wl,-dead_strip_dylibs -lssl -lcrypto -framework Network -framework Security -framework CoreFoundation
else
JYT_TLS_CFLAGS ?=
JYT_TLS_LIBS ?= -Wl,-dead_strip_dylibs -framework Network -framework Security -framework CoreFoundation
endif
else ifeq ($(UNAME_S),Linux)
# Linux uses clean-room runtime/jyt_openssl_abi.h + runtime dlopen("libssl.so.3")/("libcrypto.so.3");
# zero libssl-dev headers, zero pkg-config openssl, and zero -lssl/-lcrypto DT_NEEDED entries.
JYT_TLS_CFLAGS ?=
JYT_TLS_LIBS ?=
else
JYT_TLS_CFLAGS ?=
JYT_TLS_LIBS ?=
endif
ifeq ($(UNAME_S),Linux)
JYT_NATIVE_LOADER_LIBS ?= -ldl -lm
else
JYT_NATIVE_LOADER_LIBS ?=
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
SLIM_DIST_DIR := dist/jayotee-$(VERSION)-$(DIST_PLATFORM)-slim
LINUX_X64_DIST_DIR := dist/hey-$(VERSION)-linux-x64
DARWIN_ARM64_DIST_DIR := dist/hey-$(VERSION)-darwin-arm64
JYT_SDK_TOOLCHAIN_ROOT ?=
RUN_APP ?=
RUN_APP_NAME ?=
RUN_BUNDLE_DIR ?= dist/hey-$(VERSION)-$(DIST_PLATFORM)-run
INSTALL_PREFIX ?= /usr/local
RUNTIME_SRC := runtime/jyt_runtime_bundle.c
RUNTIME_MEMBER_NAMES := tensor tls_crypto net_web actors_jobs io_fs_proc bigint containers core
RUNTIME_MEMBER_SRCS := $(patsubst %,runtime/jyt_rt_member_%.c,$(RUNTIME_MEMBER_NAMES))
RUNTIME_MEMBER_OBJS := $(patsubst %,$(BUILD_DIR)/jyt_rt_member_%.o,$(RUNTIME_MEMBER_NAMES))
RELEASE_RUNTIME_MEMBER_OBJS := $(patsubst %,$(BUILD_DIR)/jyt_rt_release_member_%.o,$(RUNTIME_MEMBER_NAMES))
RELEASE_THINLTO_MEMBER_OBJS := $(patsubst %,$(BUILD_DIR)/jyt_rt_thinlto_member_%.o,$(RUNTIME_MEMBER_NAMES))
RUNTIME_IMPLEMENTATION_DEPS := $(RUNTIME_MEMBER_SRCS) runtime/jyt_rt_internal.h runtime/jyt_opt_sketch.h runtime/jyt_str.c runtime/jyt_str.h \
	runtime/jyt_rt_alloc.c runtime/jyt_rt_errors.c runtime/jyt_rt_strings.c \
	runtime/jyt_rt_bigint.c runtime/jyt_rt_containers.c runtime/jyt_rt_bytes.c \
	runtime/jyt_rt_callable.c runtime/pal_process_env.c runtime/pal_fs_io.c \
	runtime/pal_crypto.c runtime/pal_net_tls.c runtime/pal_web.c runtime/pal_ffi.c runtime/pal_tensor.c runtime/pal_gpu_kernel.c \
	runtime/jyt_rt_actors.c runtime/jyt_rt_workers_jobs.c \
	runtime/jyt_openssl_abi.h runtime/jyt_windows_schannel.c runtime/jyt_windows_schannel.h \
	runtime/jyt_runtime_web_shard_loop.inc runtime/jyt_runtime_web_uring.inc \
	runtime/pal_tensor_policy.inc runtime/pal_tensor_metal_cuda.inc runtime/pal_tensor_matmul.inc \
	runtime/pal_tensor_api.inc runtime/pal_tensor_ops.inc runtime/pal_tensor_graph.inc
REPL_SRC := tools/jyt_repl.jyt
JYT_RUN_FAST_SRC := runtime/jyt_run_fast.c
JYT_CLI_DRIVER_SRC := runtime/jyt_cli_driver.c
JYT_CLI_DRIVER_DEPS := runtime/jyt_cli_driver.h runtime/jyt_driver_platform.h runtime/jyt_sha256.h \
	runtime/driver_common.h runtime/driver_common.c
HOST_MULTICALL_SUBCMD_BINS := bin/jayotee-compile bin/subcmds/jayotee-compile bin/subcmds/jayotee-phase bin/subcmds/jayotee-selfc bin/subcmds/jayotee-native bin/subcmds/jayotee-openssl-flags bin/subcmds/jayotee-toolchain bin/subcmds/jayotee-help libexec/jayotee-command
HOST_MULTICALL_BINS := bin/jayotee bin/jt $(HOST_MULTICALL_SUBCMD_BINS)
LANGUAGE_SPECS := $(sort $(wildcard specs/language/*.jyt))
REPL_SPECS := $(sort $(wildcard specs/repl/*.in))
EXAMPLE_SPECS := $(sort $(wildcard examples/*.jyt))

.PHONY: value-semantics-falsification all help package-tool clean distclean rebuild fresh retest verify test test-actor-gates test-wired-regressions test-platform-regressions test-watched-red full-test examples ci language-specs example-specs native-specs native-full-test native-build-smoke sanitize-smoke actor-capacity-smoke scheduler-profile-smoke profile-smoke repl-specs repl-backend-matrix repl-selfhost-import-smoke regression-smoke docs-smoke docs-layout-smoke doc-site-canonical-smoke learning-portal-smoke doc-notation-smoke source-zip-smoke conformance-smoke compiler-contract-smoke mir-boxed-dominance-smoke version-smoke backend-world-smoke llvm-build-smoke backend-world-hang-probe-smoke llvm-actor-args-smoke llvm-expected-error-smoke llvm-build-dir-smoke llvm-toolchain-smoke dist-product-run-smoke dist-gates self-hosted-ir-handoff-smoke selfhost-llvm-emitter-smoke backend-selection-smoke backend-public-surface-smoke package-help dist dist-host dist-sdk-host dist-sdk-host-contained dist-sdk-slim dist-run-host dist-linux-x64 dist-darwin-arm64 install-host install-dist uninstall-host release-build docker-linux docker-linux-runtime docker-linux-dev docker-linux-test docker-devtools docker-devtools-arm64 docker-devtools-test

# Frozen bootstrap compilers retain their required stack limit; the canonical parser uses explicit buffers.
JYT_BUILD_STACK_KB ?= 65520
JYT_RAISE_STACK := ulimit -s $(JYT_BUILD_STACK_KB) 2>/dev/null || true;
# The self-hosted driver has one MIR consumer, the Hey LLVM emitter: MIR it cannot lower fails the build.
# Measured lane state: test/gate_stdlib_three_lanes.sh (stdlib modules, run by `make test`) and
# test/gate_examples_three_lanes.sh (examples/*.jyt, run by hand).

# The APPLICATION lane's pipeline: every HIR/MIR/LLVM byte emitted by the Hey implementations.
SELFC_PIPELINE_PRODUCT := $(BUILD_DIR)/jyt-selfc-pipeline-product
SELFC_PIPELINE := $(BUILD_DIR)/jyt-selfc-pipeline
SELFC_RESOLVER := $(BUILD_DIR)/jyt-resolve
# The native toolchain owner (tools/jyt_toolchain_core.jyt): the link and toolchain host of every native build.
# The C seed and the executables clang builds from it (P1); see update-seed below.
SEED_DIR ?= seed
SEED_COMPILER_UNITS := jyt_selfc_pipeline=tools/jyt_selfc_pipeline.jyt jyt_resolve=tools/jyt_resolve_program.jyt
SEED_BUILT_PIPELINE := $(BUILD_DIR)/jyt-selfc-pipeline-seed
SEED_RESOLVER := $(BUILD_DIR)/jyt-resolve-seed
# `make update-seed` is driven by the self-hosted product pipeline built from this tree.
SEED_PIPELINE ?= $(SELFC_PIPELINE_PRODUCT)
# Stage 1: compiler executables built by the committed seed compiler from this tree's compiler sources.
STAGE1_PIPELINE := $(BUILD_DIR)/jyt-selfc-pipeline-stage1
STAGE1_RESOLVER := $(BUILD_DIR)/jyt-resolve-stage1
TOOLCHAIN := $(BUILD_DIR)/jyt-toolchain
RELEASE_TOOLCHAIN := $(RELEASE_BUILD_DIR)/jyt-toolchain
# The product every smoke and maintainer target outside `test:` builds and runs with -- the `test:` prerequisites:
# bin/jayotee (build/jayotee -> jyt-full -> jyt-compile) and the product pipeline.
PRODUCT_TOOLS := $(BUILD_DIR)/jayotee $(BUILD_DIR)/jyt-driver $(BUILD_DIR)/jyt-full $(BUILD_DIR)/jyt-repl $(SELFC_PIPELINE_PRODUCT) $(HOST_MULTICALL_BINS)
# Smoke targets require product tools to exist (building missing ones from a clean tree) without racing to relink
# or re-bootstrap build/jayotee and build/jyt-compile in-place when multiple smoke targets run concurrently.
SMOKE_PREREQ_TOOLS = $(foreach f,$(PRODUCT_TOOLS),$(if $(wildcard $(f)),,$(f)))
SMOKE_PREREQ_HEY = $(if $(wildcard $(BUILD_DIR)/jayotee),,$(BUILD_DIR)/jayotee)
SMOKE_PREREQ_SELFC = $(if $(wildcard $(BUILD_DIR)/jyt-selfc),,$(BUILD_DIR)/jyt-selfc)
SELFC_BUILD_ARGS := build --keep-ir
BOOTSTRAP_BIN := $(BUILD_DIR)/bootstrap
JYT_BOOTSTRAP := $(BUILD_DIR)/jyt-bootstrap

export ZERO_AR_DATE := 1
ifeq ($(UNAME_S),Darwin)
JYT_REPRODUCIBLE_LDFLAGS := -Wl,-oso_prefix,$(abspath .)/
JYT_DARWIN_MIN_CFLAGS := -mmacosx-version-min=13.0
else
JYT_REPRODUCIBLE_LDFLAGS :=
JYT_DARWIN_MIN_CFLAGS :=
endif

all: $(BOOTSTRAP_BIN)
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(JYT_MAKE_JOBS)

$(BOOTSTRAP_BIN): bootstrap.c runtime/jyt_xz_boot.h runtime/jyt_driver_platform.h runtime/jyt_sha256.h | $(BUILD_STAMP)
	$(CC) -O2 -std=c11 bootstrap.c -o $@

$(JYT_BOOTSTRAP): $(BOOTSTRAP_BIN) tools/jyt_bootstrap.jyt tools/jyt_bootstrap_cache.jyt tools/jyt_bootstrap_seed.jyt
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --seed-only

# The platform libraries every direct native link of the runtime needs; tools/native_link_libs.{sh,hey} read them here.
.PHONY: print-native-link-libs
print-native-link-libs:
	@echo $(JYT_NATIVE_LOADER_LIBS)

help: package-help

$(BUILD_STAMP):
	mkdir -p $(BUILD_DIR)
	touch $(BUILD_STAMP)

# INV-1: both jyt_abi_assert.h and jyt_abi_id.h must be prerequisites, because the generated id is baked into the object's exported anchor symbol name and an #include LINE's text does not change when the included file's bytes do.
$(DEBUG_RUNTIME_OBJ): $(RUNTIME_SRC) $(RUNTIME_IMPLEMENTATION_DEPS) runtime/jyt_runtime.h runtime/jyt_runtime_internal.h runtime/jyt_native_abi.h runtime/jyt_abi_assert.h runtime/jyt_abi_id.h stdlib/Version.jyt | $(BUILD_STAMP)
	$(CC) $(JYT_CFLAGS) $(JYT_TEST_HOOKS_CFLAGS) $(JYT_TLS_CFLAGS) $(JYT_VERSION_DEFINE) -Iruntime $(JYT_RUNTIME_SECTION_CFLAGS) -c $(RUNTIME_SRC) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/jyt_rt_member_%.o: runtime/jyt_rt_member_%.c $(RUNTIME_IMPLEMENTATION_DEPS) runtime/jyt_runtime.h runtime/jyt_runtime_internal.h runtime/jyt_native_abi.h runtime/jyt_abi_assert.h runtime/jyt_abi_id.h stdlib/Version.jyt | $(BUILD_STAMP)
	$(CC) $(JYT_CFLAGS) $(JYT_DARWIN_MIN_CFLAGS) $(JYT_TEST_HOOKS_CFLAGS) $(JYT_TLS_CFLAGS) $(JYT_VERSION_DEFINE) -Iruntime $(JYT_RUNTIME_SECTION_CFLAGS) -c $< -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(DEBUG_RUNTIME_ARCHIVE): $(RUNTIME_MEMBER_OBJS) | $(BUILD_STAMP)
	rm -f $@.tmp.$$$$ && ar rcs $@.tmp.$$$$ $(RUNTIME_MEMBER_OBJS) && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/jyt_rt_release_member_%.o: runtime/jyt_rt_member_%.c $(RUNTIME_IMPLEMENTATION_DEPS) runtime/jyt_runtime.h runtime/jyt_runtime_internal.h runtime/jyt_native_abi.h runtime/jyt_abi_assert.h runtime/jyt_abi_id.h stdlib/Version.jyt | $(BUILD_STAMP)
	$(CC) $(JYT_RELEASE_CFLAGS) $(JYT_DARWIN_MIN_CFLAGS) -DJYT_RELEASE_RUNTIME=1 $(JYT_TLS_CFLAGS) $(JYT_VERSION_DEFINE) -Iruntime $(JYT_RUNTIME_SECTION_CFLAGS) -c $< -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(RELEASE_RUNTIME_ARCHIVE): $(RELEASE_RUNTIME_MEMBER_OBJS) | $(BUILD_STAMP)
	rm -f $@.tmp.$$$$ && ZERO_AR_DATE=1 ar rcs $@.tmp.$$$$ $(RELEASE_RUNTIME_MEMBER_OBJS) && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/jyt_rt_thinlto_member_%.o: runtime/jyt_rt_member_%.c $(RUNTIME_IMPLEMENTATION_DEPS) runtime/jyt_runtime.h runtime/jyt_runtime_internal.h runtime/jyt_native_abi.h runtime/jyt_abi_assert.h runtime/jyt_abi_id.h stdlib/Version.jyt | $(BUILD_STAMP)
	$(JYT_THINLTO_CC) $(JYT_RELEASE_CFLAGS) -flto=thin $(JYT_DARWIN_MIN_CFLAGS) -DJYT_RELEASE_RUNTIME=1 $(JYT_TLS_CFLAGS) $(JYT_VERSION_DEFINE) -Iruntime $(JYT_RUNTIME_SECTION_CFLAGS) -c $< -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(RELEASE_THINLTO_ARCHIVE): $(RELEASE_THINLTO_MEMBER_OBJS) | $(BUILD_STAMP)
	rm -f $@.tmp.$$$$ && ZERO_AR_DATE=1 $(JYT_THINLTO_AR) rcs $@.tmp.$$$$ $(RELEASE_THINLTO_MEMBER_OBJS) && mv -f $@.tmp.$$$$ $@

$(RELEASE_THINLTO_META): $(RELEASE_THINLTO_ARCHIVE) | $(BUILD_STAMP)
	@p="$(BUILD_DIR)/.thinlto_probe.$$$$"; \
	printf 'void _jyt_lto_probe(void) {}\n' > "$$p.c" && \
	$(JYT_THINLTO_CC) $(JYT_RELEASE_CFLAGS) $(JYT_DARWIN_MIN_CFLAGS) -S -emit-llvm "$$p.c" -o "$$p.ll" && \
	dl=$$(grep '^target datalayout' "$$p.ll" | sed 's/.*= "\(.*\)"/\1/') && \
	at=$$(grep '^attributes #0 = {' "$$p.ll" | sed 's/.*\("target-cpu"[^}]*\)}/\1/' | sed 's/[[:space:]]*$$//') && \
	printf 'datalayout=%s\nattrs=%s\n' "$$dl" "$$at" > $@.tmp.$$$$ && \
	rm -f "$$p.c" "$$p.ll" && mv -f $@.tmp.$$$$ $@

SELFC_FRONTEND_SOURCES := \
	compiler/generated/JytOperatorTokens.jyt \
	compiler/generated/final_syntax/JytFinalSyntaxNames.jyt \
	compiler/generated/final_syntax/JytFinalSyntaxNodes.jyt \
	compiler/generated/final_syntax/JytFinalSyntaxOperators.jyt \
	stdlib/Bytes.jyt \
	stdlib/Cli.jyt \
	stdlib/Collections.jyt \
	stdlib/Crypto.jyt \
	stdlib/Env.jyt \
	stdlib/Files.jyt \
	stdlib/JytDiagnostics.jyt \
	stdlib/JytEjytTemplate.jyt \
	stdlib/JytXFrontend.jyt \
	stdlib/JytHir.jyt \
	stdlib/JytHirGraph.jyt \
	stdlib/JytWorkerConstructors.jyt \
	stdlib/JytHirInference.jyt \
	stdlib/JytHirExpressions.jyt \
	stdlib/JytHirModules.jyt \
	stdlib/JytHirStatements.jyt \
	stdlib/JytHirTypes.jyt \
	stdlib/JytIr.jyt \
	stdlib/JytIntRanges.jyt \
	stdlib/JytMirBackendPrep.jyt \
	stdlib/JytMirResultAbi.jyt \
	stdlib/JytMirFacts.jyt \
	stdlib/JytMirPhysical.jyt \
	stdlib/JytMirLiveness.jyt \
	stdlib/JytLiteralData.jyt \
	stdlib/JytMir.jyt \
	stdlib/JytMirC.jyt \
	stdlib/JytMirLinkPlan.jyt \
	stdlib/JytMirLlvm.jyt \
	stdlib/JytGpuCodegen.jyt \
	stdlib/JytMirLowering.jyt \
	stdlib/JytMirOwnership.jyt \
	stdlib/JytMirSsa.jyt \
	stdlib/JytMirTier0.jyt \
	stdlib/JytMirVerify.jyt \
	stdlib/JytMirWarnings.jyt \
	stdlib/JytTargetProfile.jyt \
	stdlib/JytNames.jyt \
	stdlib/JytPhaseProfile.jyt \
	stdlib/JytModuleCache.jyt \
	stdlib/JytProgramResolution.jyt \
	stdlib/JytResolutionAttachment.jyt \
	stdlib/JytSelectorNormalize.jyt \
	stdlib/JytSource.jyt \
	stdlib/JytSymbolInterner.jyt \
	stdlib/JytSyntaxBuffer.jyt \
	stdlib/JytSyntaxTree.jyt \
	stdlib/JytTokenBuffer.jyt \
	stdlib/JytTokens.jyt \
	stdlib/Json.jyt \
	stdlib/Process.jyt \
	stdlib/Ranges.jyt \
	stdlib/Result.jyt \
	stdlib/Text.jyt \
	stdlib/Time.jyt \
	stdlib/Version.jyt \
	stdlib/runtime_bindings/JytPrelude.jyt \
	tools/jyt_compile_request.jyt \
	tools/jyt_compiler_execution.jyt \
	tools/jyt_resolve_program.jyt \
	tools/jyt_selfc_pipeline.jyt
SELFC_COMPILER_SOURCES := $(SELFC_FRONTEND_SOURCES)

.PHONY: update-seed check-seed
update-seed: $(JYT_BOOTSTRAP) $(SELFC_PIPELINE_PRODUCT) $(BUILD_DIR)/jayotee $(HOST_MULTICALL_BINS) tools/jyt_abi_id.jyt
	./bin/jayotee tools/jyt_abi_id.jyt --emit
	$(JYT_RAISE_STACK) ./$(JYT_BOOTSTRAP) update-seed --out $(SEED_DIR) --pipeline $(SEED_PIPELINE) --lower $(BUILD_DIR)/update-seed-work $(SEED_COMPILER_UNITS)
	rm -rf $(BUILD_DIR)/update-seed-work

check-seed: $(JYT_BOOTSTRAP)
	$(JYT_RAISE_STACK) ./$(JYT_BOOTSTRAP) update-seed --check $(SEED_DIR)

$(SEED_BUILT_PIPELINE): $(SEED_DIR)/SHA256SUMS bootstrap.c runtime/jyt_xz_boot.h $(RUNTIME_SRC) $(RUNTIME_IMPLEMENTATION_DEPS) runtime/jyt_abi_id.h | $(BUILD_STAMP)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --seed-only

$(SEED_RESOLVER): $(SEED_BUILT_PIPELINE)
	@test -f $@

$(STAGE1_PIPELINE): $(SEED_BUILT_PIPELINE) $(SELFC_COMPILER_SOURCES)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(JYT_MAKE_JOBS) stage1

$(STAGE1_RESOLVER): $(STAGE1_PIPELINE)
	@test -f $@

$(DEBUG_HEY_RUN_FAST_OBJ): $(JYT_RUN_FAST_SRC) $(JYT_CLI_DRIVER_DEPS) runtime/compiler_input_directory.h stdlib/Version.jyt | $(BUILD_STAMP)
	$(CC) $(JYT_CFLAGS) -O2 $(JYT_TEST_HOOKS_CFLAGS) $(JYT_VERSION_DEFINE) -Iruntime -c $(JYT_RUN_FAST_SRC) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(DEBUG_HEY_CLI_DRIVER_OBJ): $(JYT_CLI_DRIVER_SRC) $(JYT_CLI_DRIVER_DEPS) stdlib/Version.jyt | $(BUILD_STAMP)
	$(CC) $(JYT_CFLAGS) -O2 $(JYT_VERSION_DEFINE) -Iruntime -c $(JYT_CLI_DRIVER_SRC) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/jyt-compile: $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) | $(BUILD_STAMP)
	$(CC) $(JYT_CFLAGS) -O2 $(JYT_REPRODUCIBLE_LDFLAGS) $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(BUILD_DIR)/jyt-selfc: $(BUILD_DIR)/jyt-compile $(SELFC_COMPILER_SOURCES) | $(BUILD_STAMP)
	cp -f $(BUILD_DIR)/jyt-compile $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(SELFC_RESOLVER): $(BUILD_DIR)/jyt-compile $(STAGE1_PIPELINE) $(STAGE1_RESOLVER) $(SELFC_COMPILER_SOURCES)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(JYT_MAKE_JOBS) fixpoint

$(SELFC_PIPELINE_PRODUCT): $(BUILD_DIR)/jyt-compile $(SELFC_RESOLVER) $(STAGE1_PIPELINE) $(SELFC_COMPILER_SOURCES)
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(JYT_MAKE_JOBS) fixpoint

$(SELFC_PIPELINE): $(SELFC_PIPELINE_PRODUCT)
	cp -f $< $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@
	if [ -f $<.build-cache.json ]; then cp -f $<.build-cache.json $@.build-cache.json.tmp.$$$$ && mv -f $@.build-cache.json.tmp.$$$$ $@.build-cache.json; fi

$(BUILD_DIR)/jyt-full: $(SELFC_PIPELINE_PRODUCT) $(BUILD_DIR)/jyt-compile $(SELFC_RESOLVER) tools/jyt_driver.jyt tools/jyt_driver_cli.jyt tools/jyt_driver_pipeline.jyt tools/jyt_driver_runtime_cache.jyt tools/jyt_driver_targets.jyt tools/jyt_driver_target_mgr.jyt tools/jyt_build_self.jyt tools/jyt_run.jyt tools/jyt_toolchain_core.jyt tools/jyt_toolchain_test.jyt tools/jyt_repl.jyt
	@[ -x $(BOOTSTRAP_BIN) ] || $(CC) -O2 -std=c11 bootstrap.c -o $(BOOTSTRAP_BIN)
	$(JYT_RAISE_STACK) ./$(BOOTSTRAP_BIN) --jobs $(JYT_MAKE_JOBS)

$(BUILD_DIR)/jyt-driver $(TOOLCHAIN) $(BUILD_DIR)/jyt-repl: $(BUILD_DIR)/jyt-full
	@test -f $@

$(BUILD_DIR)/jayotee: $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) | $(BUILD_STAMP)
	$(CC) $(JYT_CFLAGS) -O2 $(JYT_REPRODUCIBLE_LDFLAGS) $(DEBUG_HEY_RUN_FAST_OBJ) $(DEBUG_HEY_CLI_DRIVER_OBJ) -o $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

bin/jayotee: $(BUILD_DIR)/jayotee
	@mkdir -p $(dir $@)
	cp -f $< $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

bin/jt: bin/jayotee
	@mkdir -p $(dir $@)
	ln -sfn jayotee $@

$(HOST_MULTICALL_SUBCMD_BINS): $(BUILD_DIR)/jyt-compile
	@mkdir -p $(dir $@)
	cp -f $< $@.tmp.$$$$ && chmod 0755 $@.tmp.$$$$ && mv -f $@.tmp.$$$$ $@

$(RELEASE_BUILD_STAMP):
	mkdir -p $(RELEASE_BUILD_DIR)
	touch $(RELEASE_BUILD_STAMP)

$(RELEASE_TOOLCHAIN): $(BOOTSTRAP_BIN) $(SELFC_COMPILER_SOURCES) $(RUNTIME_SRC) $(RUNTIME_IMPLEMENTATION_DEPS) $(JYT_RUN_FAST_SRC) $(JYT_CLI_DRIVER_SRC) $(JYT_CLI_DRIVER_DEPS) tools/jyt_driver.jyt tools/jyt_driver_cli.jyt tools/jyt_driver_pipeline.jyt tools/jyt_driver_runtime_cache.jyt tools/jyt_driver_targets.jyt tools/jyt_driver_target_mgr.jyt tools/jyt_build_self.jyt tools/jyt_run.jyt tools/jyt_repl.jyt tools/jyt_package.jyt stdlib/PackageAudit.jyt tools/jyt_toolchain.jyt tools/jyt_toolchain_core.jyt tools/jyt_packager.jyt tools/jyt_install.jyt stdlib/Version.jyt | $(RELEASE_BUILD_STAMP)
	$(JYT_RAISE_STACK) RELEASE_BUILD_DIR=$(RELEASE_BUILD_DIR) ./$(BOOTSTRAP_BIN) --jobs $(JYT_MAKE_JOBS) release-build

$(RELEASE_BUILD_DIR)/jayotee $(RELEASE_BUILD_DIR)/jyt-driver $(RELEASE_BUILD_DIR)/jyt-full $(RELEASE_BUILD_DIR)/jyt-selfc $(RELEASE_SELFC_RESOLVER) $(RELEASE_BUILD_DIR)/jyt-package $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline-product $(RELEASE_RUNTIME_OBJ): $(RELEASE_TOOLCHAIN)
	@test -f $@

package-tool: $(PRODUCT_TOOLS)
	./bin/jayotee build tools/jyt_package.jyt -o $(BUILD_DIR)/jyt-package-llvm

clean:
	@i=0; while [ $$i -lt 3 ]; do rm -rf $(BUILD_DIR) 2>/dev/null && exit 0; i=$$((i + 1)); sleep 1; done; \
	chmod -R u+w $(BUILD_DIR) 2>/dev/null || true; \
	find $(BUILD_DIR) -depth -mindepth 1 -exec rm -rf {} + 2>/dev/null || true; \
	rmdir $(BUILD_DIR) 2>/dev/null || true; \
	test ! -e $(BUILD_DIR)

distclean: clean
	rm -rf .jyt .jyt bootstrap $(HOST_MULTICALL_BINS) bin/jayotee-package bin/jayotee-packager bin/jayotee-install bin/jayotee-compile bin/jayotee-package bin/jayotee-packager bin/jayotee-install bin/jayotee-lsp bin/jayotee-fix bin/jayotee-rebrand bin/jayotee-audit bin/jayotee-explain

rebuild: clean all

fresh: distclean all

.PHONY: scratch build-cache-stats build-cache-prune
scratch:
	$(MAKE) clean
	$(MAKE) all JYT_BUILD_SCRATCH=1

build-cache-stats: $(JYT_BOOTSTRAP)
	@./$(JYT_BOOTSTRAP) cache stats

build-cache-prune: $(JYT_BOOTSTRAP)
	@./$(JYT_BOOTSTRAP) cache prune

# BUILD MODES: focused = fastest path to a current self-host compiler, never cleans and never removes a reusable artifact; fast = focused plus the observability contracts; full = the complete `all` product set plus those contracts. Every mode prints a machine-readable receipt line so a caller can assert which one ran.
.PHONY: build-focused build-fast build-full checkout-env-receipt

# CHECKOUT ENVIRONMENT RECEIPT: a shell last used in ANOTHER Hey checkout leaks that checkout's compiler, driver, build dir and caches into this one, presenting as an unexplained cold rebuild rather than an error -- so every build mode states which checkout-sensitive variables are in force, foreign values are a hard stop (override with JYT_ALLOW_FOREIGN_ENV=1), and cache directories are REPORTED but never fatal.
CHECKOUT_SENSITIVE_VARS := JYT_ROOT JYT_STDLIB_PATH JYT_COMPILER_BUILD_DIR
CHECKOUT_CACHE_VARS := JYT_CACHE_HOME JYT_PARSER_CACHE_DIR JYT_RUN_CACHE_DIR JYT_SOURCE_INDEX_CACHE_DIR JYT_RUNTIME_OBJECT_CACHE_DIR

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
	if [ "$$leaked" = 1 ] && [ "$${JYT_ALLOW_FOREIGN_ENV:-0}" != 1 ]; then \
	  printf '%s\n' 'A checkout-sensitive variable points outside this tree. Unset foreign HEY_* variables (or run `. ./libexec/jyt-hermetic-env.sh` from the repository root), or set JYT_ALLOW_FOREIGN_ENV=1 to accept it deliberately.' >&2; \
	  exit 65; \
	fi; \
	printf 'hey_env_receipt=ok root=%s leaked=%s\n' "$$root" "$$leaked"

build-focused: checkout-env-receipt $(BUILD_DIR)/jyt-selfc
	@if [ -x bin/jayotee ] && [ -x $(BUILD_DIR)/jyt-driver ]; then \
	  $(JYT_RAISE_STACK) ./bin/jayotee build-self focused --jobs $(JYT_MAKE_JOBS); \
	else \
	  printf 'hey_build_mode=focused cleaned=false reusable_pipeline=preserved target=%s\n' '$(BUILD_DIR)/jyt-selfc'; \
	fi
	@ls -1 $(BUILD_DIR)/jyt-selfc-pipeline-* 2>/dev/null | sed 's/^/hey_build_reused_pipeline=/' || true

build-fast: build-focused
	@printf 'hey_build_mode=fast cleaned=false\n'

build-full: checkout-env-receipt
	@if [ -x bin/jayotee ] && [ -x $(BUILD_DIR)/jyt-driver ]; then \
	  $(JYT_RAISE_STACK) ./bin/jayotee build-self full --jobs $(JYT_MAKE_JOBS); \
	else \
	  $(MAKE) all; \
	  printf 'hey_build_mode=full cleaned=false\n'; \
	fi

release-build: $(RELEASE_TOOLCHAIN) $(RELEASE_BUILD_DIR)/jayotee $(RELEASE_BUILD_DIR)/jyt-driver $(RELEASE_BUILD_DIR)/jyt-full $(RELEASE_BUILD_DIR)/jyt-selfc $(RELEASE_SELFC_RESOLVER) $(RELEASE_BUILD_DIR)/jyt-package $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline-product $(RELEASE_RUNTIME_OBJ)

retest: clean test

# Ehy templates are compiled with the program, so the Ehy programs
# are held to their spec blocks on the compiled route by test/gate_ehy_compiled_programs.sh, which owns the list.
EHY_COMPILED_PROGRAMS := $(shell sh test/gate_ehy_compiled_programs.sh --list)

language-specs: $(PRODUCT_TOOLS)
	@set -e; for spec in $(filter-out $(EHY_COMPILED_PROGRAMS),$(LANGUAGE_SPECS)); do echo "hey spec $$spec"; ./bin/jayotee test $$spec; done
	sh test/gate_ehy_compiled_programs.sh

example-specs: $(PRODUCT_TOOLS)
	@set -e; for example in $(filter-out $(EHY_COMPILED_PROGRAMS),$(EXAMPLE_SPECS)); do echo "hey example $$example"; ./bin/jayotee test $$example; done
	sh test/gate_ehy_compiled_programs.sh

native-specs: $(PRODUCT_TOOLS)
	@set -e; for spec in $(filter-out $(EHY_COMPILED_PROGRAMS),$(LANGUAGE_SPECS)); do echo "hey spec $$spec"; ./bin/jayotee test $$spec; done
	sh test/gate_ehy_compiled_programs.sh

native-full-test: $(PRODUCT_TOOLS)
	./bin/jayotee test --all

# Product builds and their program output.
native-build-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/jayotee build examples/imports_main.jyt -o $(BUILD_DIR)/imports-app
	./$(BUILD_DIR)/imports-app | grep -E 'Hello, Ada|Ada: 2' >/dev/null
	./bin/jayotee build examples/hello.jyt -o $(BUILD_DIR)/hello-native
	./$(BUILD_DIR)/hello-native | grep 'Hello, world' >/dev/null
	./bin/jayotee build specs/language/230_typed_ir_compression_native.jyt -o $(BUILD_DIR)/typed-ir-compression
	./$(BUILD_DIR)/typed-ir-compression | grep '^5$$' >/dev/null
	# RED control: a planted wrong expected value must not match.
	! ./$(BUILD_DIR)/typed-ir-compression | grep '^6$$' >/dev/null
	./bin/jayotee build specs/language/240_typed_function_native.jyt -o $(BUILD_DIR)/typed-function-native
	./$(BUILD_DIR)/typed-function-native | grep -E '^42$$|^84$$' >/dev/null
	./bin/jayotee build specs/language/260_json_string_key_fast_path.jyt -o $(BUILD_DIR)/json-string-key-fast
	./$(BUILD_DIR)/json-string-key-fast | grep 'Ada' >/dev/null
	./bin/jayotee build specs/language/300_streaming_file_and_parse_primitives.jyt -o $(BUILD_DIR)/stream-parse-native
	./$(BUILD_DIR)/stream-parse-native | grep '^123$$' >/dev/null
	./bin/jayotee build examples/pooled_counter.jyt -o $(BUILD_DIR)/pooled-counter
	./$(BUILD_DIR)/pooled-counter | grep 'visits: 2' >/dev/null

scheduler-profile-smoke: $(PRODUCT_TOOLS)
	test/regression_scheduler_profile_matrix.sh
	test/regression_scheduler_contention_reduction.sh
	test/regression_generation2_scheduler.sh

# The product profiles its own compiled binary.
profile-smoke: $(PRODUCT_TOOLS)
	rm -rf $(BUILD_DIR)/profile-smoke
	./bin/subcmds/jayotee-profile-native test/fixtures/workloads/c10k_actor_ping.jyt --out $(BUILD_DIR)/profile-smoke >/dev/null
	test -s $(BUILD_DIR)/profile-smoke/report.txt

repl-specs: $(SMOKE_PREREQ_TOOLS)
	@set -e; for spec in $(REPL_SPECS); do echo "hey repl spec $$spec"; test/run_repl_spec.sh $$spec; done

repl-backend-matrix: $(SMOKE_PREREQ_SELFC) $(SMOKE_PREREQ_TOOLS)
	test/run_repl_backend_matrix.sh

repl-selfhost-import-smoke: $(SMOKE_PREREQ_TOOLS)
	test/run_repl_selfhost_import_smoke.sh

actor-capacity-smoke: all
	./bin/jayotee build test/fixtures/workloads/actor_capacity.jyt -o $(BUILD_DIR)/actor-capacity-smoke >/dev/null
	$(BUILD_DIR)/actor-capacity-smoke 10000 80 > $(BUILD_DIR)/actor-capacity-smoke.out
	grep '^status=ok$$' $(BUILD_DIR)/actor-capacity-smoke.out >/dev/null
	grep '^actors=10000$$' $(BUILD_DIR)/actor-capacity-smoke.out >/dev/null

doc-notation-smoke:
	! grep -R "push(xs" README.md docs/developers/00-quick-start.md docs/developers/01-language-guide.md docs/developers/10-repl-recipes.md docs/developers/tutorial.md examples >/dev/null
	! grep -R "push(items" examples >/dev/null

# Actor shutdown gate: interpreter actor paths stay data-race free (TSan strict) and memory-error free during execution (ASan with detect_leaks=0 -- the end-of-process leak audit is a separate ledgered item).
SANITIZE_SMOKE_SPECS := specs/language/975_named_jobs_reliability.jyt specs/language/976_named_jobs_cancellation.jyt specs/language/981_named_jobs_adaptive_scaling.jyt specs/language/986_named_jobs_partitioned.jyt specs/language/988_thin_job_declaration.jyt specs/language/991_scheduler_contention_reduction.jyt specs/language/992_generation2_scheduler.jyt specs/language/993_reactor_persistent_registration_stress.jyt specs/language/030_actor_echo.jyt specs/language/100_supervisor_restart.jyt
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
	  JYT_LLVM_CC="$(TSAN_CC) -fsanitize=thread -fno-omit-frame-pointer" ./bin/jayotee build "$$spec" -o "$(BUILD_DIR)/sanitize-bins/tsan-$$safe" >/dev/null || exit 1; \
	  "$(BUILD_DIR)/sanitize-bins/tsan-$$safe" >/dev/null 2>$(BUILD_DIR)/sanitize-tsan.log || { cat $(BUILD_DIR)/sanitize-tsan.log; exit 1; }; \
	  if grep -q "WARNING: ThreadSanitizer" $(BUILD_DIR)/sanitize-tsan.log; then cat $(BUILD_DIR)/sanitize-tsan.log; exit 1; fi; \
	done
	@for spec in $(SANITIZE_SMOKE_SPECS); do \
	  echo "asan+ubsan $$spec"; \
	  safe=$$(printf '%s' "$$spec" | tr '/.' '__'); \
	  JYT_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/jayotee build "$$spec" -o "$(BUILD_DIR)/sanitize-bins/asan-$$safe" >/dev/null || exit 1; \
	  ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) "$(BUILD_DIR)/sanitize-bins/asan-$$safe" >/dev/null 2>$(BUILD_DIR)/sanitize-asan.log || { cat $(BUILD_DIR)/sanitize-asan.log; exit 1; }; \
	done
	@echo "tsan reactor shutdown program"
	@JYT_LLVM_CC="$(TSAN_CC) -fsanitize=thread -fno-omit-frame-pointer" ./bin/jayotee build test/fixtures/compiler/reactor_shutdown_app.jyt -o $(BUILD_DIR)/sanitize-bins/reactor-tsan >/dev/null
	@$(BUILD_DIR)/sanitize-bins/reactor-tsan >/dev/null 2>$(BUILD_DIR)/sanitize-reactor-tsan.log || { cat $(BUILD_DIR)/sanitize-reactor-tsan.log; exit 1; }
	@! grep -q "WARNING: ThreadSanitizer" $(BUILD_DIR)/sanitize-reactor-tsan.log
	@echo "asan+ubsan reactor shutdown program"
	@JYT_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/jayotee build test/fixtures/compiler/reactor_shutdown_app.jyt -o $(BUILD_DIR)/sanitize-bins/reactor-asan >/dev/null
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) $(BUILD_DIR)/sanitize-bins/reactor-asan >/dev/null 2>$(BUILD_DIR)/sanitize-reactor-asan.log || { cat $(BUILD_DIR)/sanitize-reactor-asan.log; exit 1; }
	@echo "tsan I5 refcount field: actor.send + Jobs.enqueue, with and without JYT_RC_ASSERT"
	@JYT_LLVM_CC="$(TSAN_CC) -fsanitize=thread -fno-omit-frame-pointer" ./bin/jayotee build test/fixtures/compiler/rc_field_tsan_workload.jyt -o $(BUILD_DIR)/sanitize-bins/rcfield-tsan >/dev/null
	@for mode in "" 1; do \
	  JYT_RC_ASSERT=$$mode $(BUILD_DIR)/sanitize-bins/rcfield-tsan >/dev/null 2>$(BUILD_DIR)/sanitize-rcfield-tsan.log || { cat $(BUILD_DIR)/sanitize-rcfield-tsan.log; exit 1; }; \
	  if grep -q "WARNING: ThreadSanitizer" $(BUILD_DIR)/sanitize-rcfield-tsan.log; then cat $(BUILD_DIR)/sanitize-rcfield-tsan.log; exit 1; fi; \
	  if grep -q "JYT_RC_ASSERT violation" $(BUILD_DIR)/sanitize-rcfield-tsan.log; then cat $(BUILD_DIR)/sanitize-rcfield-tsan.log; exit 1; fi; \
	done
	@echo "asan+ubsan I5 refcount field: actor.send + Jobs.enqueue, with and without JYT_RC_ASSERT"
	@JYT_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/jayotee build test/fixtures/compiler/rc_field_tsan_workload.jyt -o $(BUILD_DIR)/sanitize-bins/rcfield-asan >/dev/null
	@for mode in "" 1; do \
	  ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) JYT_RC_ASSERT=$$mode $(BUILD_DIR)/sanitize-bins/rcfield-asan >/dev/null 2>$(BUILD_DIR)/sanitize-rcfield-asan.log || { cat $(BUILD_DIR)/sanitize-rcfield-asan.log; exit 1; }; \
	  if grep -q "ERROR: AddressSanitizer" $(BUILD_DIR)/sanitize-rcfield-asan.log; then cat $(BUILD_DIR)/sanitize-rcfield-asan.log; exit 1; fi; \
	done
	@echo "asan+ubsan I5 copy-on-write value-semantics workload"
	@JYT_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/jayotee build test/fixtures/compiler/rc_cow_ab_workload.jyt -o $(BUILD_DIR)/sanitize-bins/rccow-asan >/dev/null
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) $(BUILD_DIR)/sanitize-bins/rccow-asan >/dev/null 2>$(BUILD_DIR)/sanitize-rccow-asan.log || { cat $(BUILD_DIR)/sanitize-rccow-asan.log; exit 1; }
	@if grep -q "ERROR: AddressSanitizer" $(BUILD_DIR)/sanitize-rccow-asan.log; then cat $(BUILD_DIR)/sanitize-rccow-asan.log; exit 1; fi
	@echo "asan+ubsan web bounded connection pool"
	@JYT_LLVM_CC="$(ASAN_CC) $(ASAN_UBSAN_FLAGS)" ./bin/jayotee build test/fixtures/web_conn_pool/serve_pool_finite.jyt -o $(BUILD_DIR)/sanitize-bins/pool-asan >/dev/null
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) $(BUILD_DIR)/sanitize-bins/pool-asan >/dev/null 2>$(BUILD_DIR)/sanitize-pool-asan.log || { cat $(BUILD_DIR)/sanitize-pool-asan.log; exit 1; }
	@! grep -q "AddressSanitizer" $(BUILD_DIR)/sanitize-pool-asan.log || { cat $(BUILD_DIR)/sanitize-pool-asan.log; exit 1; }
	@echo "asan+ubsan web bounded connection pool SATURATED past its bound"
	@ASAN_OPTIONS=$(ASAN_SMOKE_OPTIONS) JYT_WEB_MAX_CONNECTIONS=2 $(BUILD_DIR)/sanitize-bins/pool-asan >/dev/null 2>$(BUILD_DIR)/sanitize-pool-asan-saturated.log || { cat $(BUILD_DIR)/sanitize-pool-asan-saturated.log; exit 1; }
	@! grep -q "AddressSanitizer" $(BUILD_DIR)/sanitize-pool-asan-saturated.log || { cat $(BUILD_DIR)/sanitize-pool-asan-saturated.log; exit 1; }
	@echo "sanitize-smoke ok"

docs-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/jayotee tools/check_markdown_links.jyt | grep 'docs ok' >/dev/null
	./bin/jayotee tools/check_tutorial_docs.jyt | grep 'tutorial docs ok' >/dev/null
	./bin/jayotee tools/check_docs_information_architecture.jyt | grep 'developer docs information architecture ok' >/dev/null
	./bin/jayotee tour verify | grep 'tour verify ok lessons=8' >/dev/null
	./bin/jayotee challenge verify | grep 'challenge verify ok challenges=4' >/dev/null
	./bin/jayotee learn build --out $(BUILD_DIR)/docs-learning-portal | grep 'static learning portal build ok' >/dev/null
	./bin/jayotee tools/check_ergonomic_examples.jyt | grep 'ergonomic docs and examples ok' >/dev/null

learning-portal-smoke: all
	test/regression_learning_portal_product_lane.sh
	test/regression_learning_portal.sh

docs-layout-smoke:
	rm -rf $(BUILD_DIR)/docs-layout-reference $(BUILD_DIR)/docs-layout-water
	./bin/jayotee doc-site --source . --out $(BUILD_DIR)/docs-layout-reference --kind developers --theme reference --layout sidebar --jobs 2 >/dev/null
	./bin/jayotee doc-site --source . --out $(BUILD_DIR)/docs-layout-water --kind developers --theme water --layout topbar --jobs 2 >/dev/null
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
	test -f $(BUILD_DIR)/docs-layout-reference/learn/assets/jyt-browser.js
	test -f $(BUILD_DIR)/docs-layout-water/learn/index.html
	! grep -R '/api/run' $(BUILD_DIR)/docs-layout-reference/learn $(BUILD_DIR)/docs-layout-water/learn >/dev/null
	! grep -R 'bootstrap@' $(BUILD_DIR)/docs-layout-reference $(BUILD_DIR)/docs-layout-water >/dev/null
	grep '<link rel="canonical" href="https://hey-lang.org/docs/index.html">' $(BUILD_DIR)/docs-layout-reference/index.html >/dev/null
	grep '<link rel="canonical" href="https://hey-lang.org/docs/docs__developers__workers.html">' $(BUILD_DIR)/docs-layout-reference/docs__developers__workers.html >/dev/null

doc-site-canonical-smoke: all
	test/regression_doc_site_canonical.sh

version-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/subcmds/jayotee-version current | grep '^$(VERSION)$$' >/dev/null
	./bin/subcmds/jayotee-version current-tag | grep '^v$(VERSION)$$' >/dev/null
	./bin/subcmds/jayotee-version next | grep '^[0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*$$' >/dev/null
	test "$$(./bin/subcmds/jayotee-version next)" != "$(VERSION)"
	./bin/jayotee test specs/language/675_version_module_single_source.jyt
	./bin/jayotee --version | grep '^$(VERSION)$$' >/dev/null
	./bin/jayotee -i --version | grep '^$(VERSION)$$' >/dev/null
	./libexec/test --version | grep '^$(VERSION)$$' >/dev/null
	./libexec/jyt-zip-source --version | grep '^$(VERSION)$$' >/dev/null
	! grep -R "^VERSION=\"0\.99\." bin >/dev/null
	! grep -R "printf '0\.99\.[0-9][0-9]*a\\n'" bin >/dev/null

source-zip-smoke: $(SMOKE_PREREQ_TOOLS)
	./libexec/jyt-zip-source --out $(BUILD_DIR)/source-zip-smoke.zip >/dev/null
	./bin/jayotee tools/check_source_archive.jyt $(BUILD_DIR)/source-zip-smoke.zip $(BUILD_DIR)/source-zip-smoke-extract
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
	test/regression_jyt_cache_compiler_build_dir.sh
	test/regression_jyt_calibrate.sh
	test/regression_1195_actor_footprint_bound.sh
	test/regression_1196_actor_send_single_clone.sh
	test/regression_tvos_prohibited_apis.sh
	test/regression_metamorphic_comments.sh
	test/regression_frontend_comment_strip.sh

# The value-semantics guard's falsification harness, and the acceptance gate for every I5 (refcount + copy-on-write) stage: kept out of regression-smoke because it TRANSIENTLY appends a probe symbol to runtime/jyt_rt_alloc.c, so it must not run concurrently with another build of this tree.
value-semantics-falsification: $(PRODUCT_TOOLS)
	test/regression_value_semantics_falsification.sh

backend-world-smoke: $(SMOKE_PREREQ_TOOLS)
	rm -rf $(BUILD_DIR)/backend-world-smoke
	./bin/subcmds/jayotee-backend-world --paths "examples/hello.jyt examples/llvm_scalar_smoke.jyt specs/language/358_function_branch_returns.jyt" --backends llvm --out $(BUILD_DIR)/backend-world-smoke | grep 'winner_by_coverage=' >/dev/null
	./bin/subcmds/jayotee-backend-world --paths "examples/hello.jyt tools/check_markdown_links.jyt test/fixtures/workloads/c10k_actor_ping.jyt" --backends llvm --out $(BUILD_DIR)/backend-world-scope-smoke > $(BUILD_DIR)/backend-world-scope-smoke.out
	grep 'backend_scope_summary=language_surface' $(BUILD_DIR)/backend-world-scope-smoke.out >/dev/null
	grep 'backend_scope_summary=development_tooling' $(BUILD_DIR)/backend-world-scope-smoke.out >/dev/null
	grep 'backend_scope_summary=challenge_benchmark' $(BUILD_DIR)/backend-world-scope-smoke.out >/dev/null
	test -s $(BUILD_DIR)/backend-world-smoke/backend-world.tsv
	grep '^examples/hello.jyt	llvm	' $(BUILD_DIR)/backend-world-smoke/backend-world.tsv >/dev/null

llvm-build-smoke: $(SMOKE_PREREQ_TOOLS)
	test/run_llvm_build_smoke.sh



llvm-mir-example-world: $(SMOKE_PREREQ_TOOLS)
	./bin/subcmds/jayotee-backend-world --paths "$(EXAMPLE_SPECS)" --backends llvm --out $(BUILD_DIR)/llvm-mir-example-world

backend-world-hang-probe-smoke: $(SMOKE_PREREQ_TOOLS)
	./bin/subcmds/jayotee-backend-world-hang-probe --paths examples/hello.jyt --backends llvm --per-row-timeout-seconds 20 --build-timeout-seconds 15 --run-timeout-seconds 5 --out $(BUILD_DIR)/backend-world-hang-probe-smoke | grep 'hang_probe_summary status=ok' >/dev/null


llvm-actor-args-smoke: $(SMOKE_PREREQ_TOOLS)
	test/run_llvm_actor_args_smoke.sh

llvm-expected-error-smoke: $(SMOKE_PREREQ_TOOLS)
	@for spec in specs/language/055_fail_statement.jyt specs/language/056_runtime_error_send.jyt specs/language/361_spawn_named_negative.jyt specs/language/637_supervise_named_negative.jyt examples/runtime_error_sub.jyt examples/fail_statement.jyt examples/runtime_error_send.jyt; do \
	  safe=$$(printf '%s' "$$spec" | tr '/.' '__'); \
	  ./bin/jayotee build "$$spec" -o $(BUILD_DIR)/llvm-expected-$$safe >/dev/null || { echo "llvm-expected-error-smoke: product build failed: $$spec"; exit 1; }; \
	  if $(BUILD_DIR)/llvm-expected-$$safe >$(BUILD_DIR)/llvm-expected-$$safe.out 2>$(BUILD_DIR)/llvm-expected-$$safe.err; then echo "expected llvm error did not fail: $$spec"; exit 1; fi; \
	  grep 'hey error:' $(BUILD_DIR)/llvm-expected-$$safe.err >/dev/null || { echo "llvm-expected-error-smoke: no hey error: line: $$spec"; exit 1; }; \
	done
	@# RED control: a program that succeeds must not pass as an expected error.
	@./bin/jayotee build examples/hello.jyt -o $(BUILD_DIR)/llvm-expected-red-hello >/dev/null
	@$(BUILD_DIR)/llvm-expected-red-hello >/dev/null 2>$(BUILD_DIR)/llvm-expected-red-hello.err
	@! grep 'hey error:' $(BUILD_DIR)/llvm-expected-red-hello.err >/dev/null

# Each smoke program is built one by one by the product.
llvm-build-dir-smoke: $(SMOKE_PREREQ_TOOLS)
	rm -rf $(BUILD_DIR)/llvm-build-dir-smoke
	mkdir -p $(BUILD_DIR)/llvm-build-dir-smoke
	./bin/jayotee build examples/llvm_scalar_smoke.jyt -o $(BUILD_DIR)/llvm-build-dir-smoke/scalar >/dev/null
	./bin/jayotee build examples/llvm_runtime_call_smoke.jyt -o $(BUILD_DIR)/llvm-build-dir-smoke/runtime_calls >/dev/null
	$(BUILD_DIR)/llvm-build-dir-smoke/scalar | grep -E 'llvm smoke|42' >/dev/null
	$(BUILD_DIR)/llvm-build-dir-smoke/runtime_calls | grep 'alpha beta' >/dev/null
	! $(BUILD_DIR)/llvm-build-dir-smoke/runtime_calls | grep 'alpha gamma' >/dev/null

# The product toolchain owner: its compiler path, its typed link-input record, and its refusal of extra flags.
llvm-toolchain-smoke: $(SMOKE_PREREQ_HEY)
	test -x "$$(command -v "$$(./bin/jayotee toolchain --compiler-path)")"
	./bin/jayotee toolchain --link-inputs | grep '"schema":"hey-current-link-inputs-v2"' >/dev/null
	! ./bin/jayotee toolchain --link-inputs --target x86_64-unknown-linux-gnu >/dev/null 2>&1

dist-product-run-smoke: dist-host
	JYT_DIST_DIR=$(DIST_DIR) JYT_RELEASE_JOBS=$${JYT_RELEASE_JOBS:-2} test/run_release_b_dist_verify.sh


dist-gates: dist-product-run-smoke
selfhost-llvm-emitter-smoke: $(SMOKE_PREREQ_TOOLS)
	test/regression_selfc_llvm_emitter.sh

self-hosted-ir-handoff-smoke: $(SMOKE_PREREQ_TOOLS) $(SMOKE_PREREQ_SELFC)
	rm -f $(BUILD_DIR)/self-hosted-mir-smoke.mir
	./bin/subcmds/jayotee-selfc --emit-mir test/fixtures/compiler/ir_scalar_smoke.jyt -o $(BUILD_DIR)/self-hosted-mir-smoke.mir >/dev/null
	grep -F 'hey-mir' $(BUILD_DIR)/self-hosted-mir-smoke.mir >/dev/null

# The product is the only compiler: bin/jayotee build is the self-hosted driver and its receipt names the route.
backend-selection-smoke: $(SMOKE_PREREQ_TOOLS)
	rm -f $(BUILD_DIR)/hello-backend-default $(BUILD_DIR)/hello-backend-native-c
	./bin/jayotee build --receipt examples/hello.jyt -o $(BUILD_DIR)/hello-backend-default > $(BUILD_DIR)/hello-backend-default.receipt
	grep -qx 'selfhost_emitter_backend=llvm' $(BUILD_DIR)/hello-backend-default.receipt
	grep -qx 'selfhost_output_backend=llvm' $(BUILD_DIR)/hello-backend-default.receipt
	grep -qx 'selfhost_consumer=hey-llvm-text' $(BUILD_DIR)/hello-backend-default.receipt
	grep -q '^selfhost_hir=hey-hir-' $(BUILD_DIR)/hello-backend-default.receipt
	grep -q '^selfhost_mir=hey-mir-' $(BUILD_DIR)/hello-backend-default.receipt
	$(BUILD_DIR)/hello-backend-default | grep 'Hello, world' >/dev/null
	# RED: there is no backend selector; hey build refuses the option (exit 2) and writes nothing.
	! ./bin/jayotee build '--back''end' native-c examples/hello.jyt -o $(BUILD_DIR)/hello-backend-native-c >/dev/null 2>&1
	test ! -e $(BUILD_DIR)/hello-backend-native-c
	./bin/jayotee test specs/compiler/944_default_north_star_backend_contract.jyt

backend-public-surface-smoke: $(SMOKE_PREREQ_HEY)
	./bin/jayotee help >/dev/null
	! ./bin/jayotee help | grep -- '--r[u]nner' >/dev/null
	! ./bin/jayotee build '--run''ner' llvm examples/hello.jyt -o $(BUILD_DIR)/backend-public-surface-runner >/dev/null 2>&1
	! grep -R -- '--r[u]nner' README.md docs/developers/00-quick-start.md docs/developers/tutorial.md docs/README.md >/dev/null

package-help:
	@echo 'Useful targets:'
	@echo '  make rebuild   clean build/ and rebuild the Hey toolchain'
	@echo '  make fresh     clean build/ and .jyt/ then rebuild the Hey toolchain'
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
	@echo '  bin/subcmds/jayotee-test    legacy compatibility test helper'
	@echo '  bin/jayotee test --all  run language, REPL, and example specs'
	@echo '  make native-full-test run language, REPL, and example specs'
	@echo '  make native-build-smoke build and run product-built (bin/jayotee build) native apps'
	@echo '  make regression-smoke run implementation-bug regression checks'
	@echo '  make scheduler-profile-smoke verify independent scheduler cost matrices'
	@echo '  make profile-smoke verify native profiling harness'
	@echo '  make backend-selection-smoke verify selfhost-LLVM/HIR/MIR/LLVM is the default'
	@echo '  bin/subcmds/jayotee-profile-native profile one native-built Hey program'
	@echo '  libexec/jyt-zip-source create a source handoff zip and continuation prompt'
	@echo '  make learning-portal-smoke verify static browser runtime and docs integration'
	@echo '  make source-zip-smoke verify source handoff zip excludes generated cruft'
	@echo '  make version-smoke verify stdlib/Version.jyt is the single source of active version truth'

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
	sh test/regression_jyt_packager.sh
	sh test/gate_jyt_toolchain_routes.sh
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
	# runtime/jyt_abi_id.h covers every runtime export signature: adding, removing or re-signing one must change it.
	./bin/jayotee tools/jyt_abi_id.jyt --verify
	ruby test/gate_abi_id_covers_exports.rb
	# The committed C seed is written for this runtime ABI: its manifest and every unit name runtime/jyt_abi_id.h's id.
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
	sh test/gate_interactive_jyt_repl.sh
	sh test/gate_v011_missing_program_and_sdk_ux.sh
	sh test/gate_v012_jayotee_cli_and_extensions.sh
	sh test/gate_v013_jyt_native_and_env.sh
	./bin/jayotee tools/string_length_ratchet.jyt --check
	bash test/gate_string_length_stored.sh
	./bin/jayotee test/minispec/supervision_expression_children_spec.jyt
	sh test/regression_boxed_boolean_false_truthy.sh
	ruby test/warn_boxed_and_narrowing_test.rb
	ruby test/optional_pkg_import_and_lock_trim_test.rb
	ruby test/sds_cow_and_jytstr_fastpath_test.rb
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
	$(DOCKER) run --rm $(DOCKER_DEV_IMAGE) sh -lc 'hey test /opt/hey/examples/hello.jyt' | grep 'PASS: hello world' >/dev/null
	$(DOCKER) run --rm $(DOCKER_DEV_IMAGE) sh -lc 'hey build /opt/hey/examples/hello.jyt -o /tmp/hello && /tmp/hello' | grep 'Hello, world' >/dev/null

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
production-no-compiler: $(BUILD_DIR)/jyt-selfc $(BUILD_DIR)/jyt-toolchain $(DEBUG_RUNTIME_OBJ)
	sh test/gate_run_bundle_no_compiler.sh
	sh test/gate_runtime_no_compiler.sh $(DEBUG_RUNTIME_OBJ)

dist-app: dist-run-host

# Build the compiler SDK for the current machine; JYT_SDK_TOOLCHAIN_ROOT may point at a relocatable tree containing bin/clang and its linker/resources.
dist-host: dist-sdk-host

dist-sdk-host: release-build
	$(RELEASE_BUILD_DIR)/jayotee tools/jyt_dist_stage.jyt --kind sdk --dest $(DIST_DIR) --bootstrap $(RELEASE_TOOLCHAIN) --pipeline $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline-product --hey $(RELEASE_BUILD_DIR)/jayotee --driver $(RELEASE_BUILD_DIR)/jyt-driver --jyt-full $(RELEASE_BUILD_DIR)/jyt-full --repl $(RELEASE_BUILD_DIR)/jyt-repl --selfc $(RELEASE_BUILD_DIR)/jyt-selfc --resolver $(RELEASE_SELFC_RESOLVER) --package $(RELEASE_BUILD_DIR)/jyt-package --runtime-object $(RELEASE_RUNTIME_OBJ) --target $(DIST_PLATFORM) $(if $(JYT_SDK_TOOLCHAIN_ROOT),--toolchain-root $(JYT_SDK_TOOLCHAIN_ROOT),) $(if $(JYT_SDK_SYSROOT_ROOT),--sysroot-root $(JYT_SDK_SYSROOT_ROOT),) $(if $(JYT_SDK_NATIVE_ROOT),--native-root $(JYT_SDK_NATIVE_ROOT),)

$(BUILD_DIR)/jyt-lsp: $(PRODUCT_TOOLS) tools/jyt_lsp.jyt
	./bin/jayotee build --release tools/jyt_lsp.jyt -o $@

$(BUILD_DIR)/jyt-fix: $(PRODUCT_TOOLS) tools/jyt_fix.jyt
	./bin/jayotee build --release tools/jyt_fix.jyt -o $@

$(BUILD_DIR)/jyt-rebrand: $(PRODUCT_TOOLS) tools/jyt_rebrand.jyt tools/jyt_brand_common.jyt
	./bin/jayotee build --release tools/jyt_rebrand.jyt -o $@

$(BUILD_DIR)/jyt-explain: $(PRODUCT_TOOLS) tools/jyt_explain.jyt
	./bin/jayotee build --release tools/jyt_explain.jyt -o $@

$(BUILD_DIR)/jyt-audit: $(PRODUCT_TOOLS) tools/jyt_audit.jyt
	./bin/jayotee build --release tools/jyt_audit.jyt -o $@

$(BUILD_DIR)/jyt-native-gen: $(PRODUCT_TOOLS) tools/jyt_native_generate.jyt
	./bin/jayotee build --release tools/jyt_native_generate.jyt -o $@

# Slim hermetic Jayotee codegen SDK (opt + llc + lld + prebuilt -O3 -DNDEBUG libjyt_rt.a + ThinLTO bitcode archive + clean-room stubs; zero clang).
dist-sdk-slim: $(PRODUCT_TOOLS) $(BUILD_DIR)/jyt-toolchain $(BUILD_DIR)/jyt-resolve $(BUILD_DIR)/jyt-lsp $(BUILD_DIR)/jyt-fix $(BUILD_DIR)/jyt-rebrand $(BUILD_DIR)/jyt-explain $(BUILD_DIR)/jyt-audit $(BUILD_DIR)/jyt-native-gen $(RELEASE_RUNTIME_ARCHIVE) $(RELEASE_THINLTO_ARCHIVE) $(RELEASE_THINLTO_META)
	$(BUILD_DIR)/jayotee tools/jyt_codegen_sdk.jyt --target $(DIST_PLATFORM) --dest $(SLIM_DIST_DIR) --runtime-archive $(RELEASE_RUNTIME_ARCHIVE) --thinlto-archive $(RELEASE_THINLTO_ARCHIVE) --out-archive $(SLIM_DIST_DIR).tar.gz

# Require a target-contained SDK: compiler tools/resources, target sysroot, and relocatable native libraries are supplied as explicit trees.
dist-sdk-host-contained:
	@test -n "$(JYT_SDK_TOOLCHAIN_ROOT)" || { echo "JYT_SDK_TOOLCHAIN_ROOT is required" >&2; exit 2; }
	@test -n "$(JYT_SDK_SYSROOT_ROOT)" || { echo "JYT_SDK_SYSROOT_ROOT is required" >&2; exit 2; }
	@test -n "$(JYT_SDK_NATIVE_ROOT)" || { echo "JYT_SDK_NATIVE_ROOT is required" >&2; exit 2; }
	$(MAKE) --no-print-directory dist-sdk-host \
		JYT_SDK_TOOLCHAIN_ROOT="$(JYT_SDK_TOOLCHAIN_ROOT)" \
		JYT_SDK_SYSROOT_ROOT="$(JYT_SDK_SYSROOT_ROOT)" \
		JYT_SDK_NATIVE_ROOT="$(JYT_SDK_NATIVE_ROOT)"

# Stage one already-compiled application without any compiler. Example: make dist-run-host RUN_APP=build/my-app RUN_APP_NAME=my-app
dist-run-host:
	@test -n "$(RUN_APP)" || { echo "RUN_APP is required" >&2; exit 2; }
	$(BUILD_DIR)/jayotee tools/jyt_dist_stage.jyt --kind run --dest $(RUN_BUNDLE_DIR) --app $(RUN_APP) $(if $(RUN_APP_NAME),--name $(RUN_APP_NAME),) --target $(DIST_PLATFORM) $(if $(JYT_RUN_NATIVE_ROOT),--native-root $(JYT_RUN_NATIVE_ROOT),)

install-host: dist-host
	mkdir -p $(DESTDIR)$(INSTALL_PREFIX)/lib/hey $(DESTDIR)$(INSTALL_PREFIX)/bin
	rm -rf $(DESTDIR)$(INSTALL_PREFIX)/lib/hey/$(notdir $(DIST_DIR))
	cp -R $(DIST_DIR) $(DESTDIR)$(INSTALL_PREFIX)/lib/hey/$(notdir $(DIST_DIR))
	ln -sf ../lib/hey/$(notdir $(DIST_DIR))/bin/jayotee $(DESTDIR)$(INSTALL_PREFIX)/bin/jayotee
	ln -sf ../lib/hey/$(notdir $(DIST_DIR))/bin/jayotee-selfc $(DESTDIR)$(INSTALL_PREFIX)/bin/jayotee-selfc
	ln -sf ../lib/hey/$(notdir $(DIST_DIR))/bin/jayotee-package $(DESTDIR)$(INSTALL_PREFIX)/bin/jayotee-package
	printf "installed $(notdir $(DIST_DIR)) under $(DESTDIR)$(INSTALL_PREFIX)\n"

install-dist: install-host

uninstall-host:
	rm -f $(DESTDIR)$(INSTALL_PREFIX)/bin/jayotee $(DESTDIR)$(INSTALL_PREFIX)/bin/jayotee-selfc $(DESTDIR)$(INSTALL_PREFIX)/bin/jayotee-package
	rm -rf $(DESTDIR)$(INSTALL_PREFIX)/lib/hey/$(notdir $(DIST_DIR))
	printf "removed $(notdir $(DIST_DIR)) from $(DESTDIR)$(INSTALL_PREFIX)\n"

dist-linux-x64: release-build
	@if [ "$(DIST_PLATFORM)" != "linux-x64" ]; then echo "dist-linux-x64 requires a linux-x64 build host or cross compiler"; exit 2; fi
	$(RELEASE_BUILD_DIR)/jayotee tools/jyt_dist_stage.jyt --dest $(LINUX_X64_DIST_DIR) --bootstrap $(RELEASE_TOOLCHAIN) --pipeline $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline-product --hey $(RELEASE_BUILD_DIR)/jayotee --driver $(RELEASE_BUILD_DIR)/jyt-driver --jyt-full $(RELEASE_BUILD_DIR)/jyt-full --repl $(RELEASE_BUILD_DIR)/jyt-repl --selfc $(RELEASE_BUILD_DIR)/jyt-selfc --resolver $(RELEASE_SELFC_RESOLVER) --package $(RELEASE_BUILD_DIR)/jyt-package --runtime-object $(RELEASE_RUNTIME_OBJ) --target linux-x64 $(if $(JYT_SDK_TOOLCHAIN_ROOT),--toolchain-root $(JYT_SDK_TOOLCHAIN_ROOT),) $(if $(JYT_SDK_SYSROOT_ROOT),--sysroot-root $(JYT_SDK_SYSROOT_ROOT),) $(if $(JYT_SDK_NATIVE_ROOT),--native-root $(JYT_SDK_NATIVE_ROOT),)

dist-darwin-arm64: release-build
	@if [ "$(DIST_PLATFORM)" != "darwin-arm64" ]; then echo "dist-darwin-arm64 requires an Apple Silicon macOS build host or cross compiler"; exit 2; fi
	$(RELEASE_BUILD_DIR)/jayotee tools/jyt_dist_stage.jyt --dest $(DARWIN_ARM64_DIST_DIR) --bootstrap $(RELEASE_TOOLCHAIN) --pipeline $(RELEASE_BUILD_DIR)/jyt-selfc-pipeline-product --hey $(RELEASE_BUILD_DIR)/jayotee --driver $(RELEASE_BUILD_DIR)/jyt-driver --jyt-full $(RELEASE_BUILD_DIR)/jyt-full --repl $(RELEASE_BUILD_DIR)/jyt-repl --selfc $(RELEASE_BUILD_DIR)/jyt-selfc --resolver $(RELEASE_SELFC_RESOLVER) --package $(RELEASE_BUILD_DIR)/jyt-package --runtime-object $(RELEASE_RUNTIME_OBJ) --target darwin-arm64 $(if $(JYT_SDK_TOOLCHAIN_ROOT),--toolchain-root $(JYT_SDK_TOOLCHAIN_ROOT),) $(if $(JYT_SDK_SYSROOT_ROOT),--sysroot-root $(JYT_SDK_SYSROOT_ROOT),) $(if $(JYT_SDK_NATIVE_ROOT),--native-root $(JYT_SDK_NATIVE_ROOT),)

.PHONY: llvm-v205-unsupported-closure
llvm-v205-unsupported-closure: $(PRODUCT_TOOLS)
	JYT_LLVM_UNSUPPORTED_JOBS=$${JYT_LLVM_UNSUPPORTED_JOBS:-4} test/run_llvm_v205_unsupported_build_closure.sh

windows-cross-verify: $(PRODUCT_TOOLS)
	test/run_windows_cross_verify.sh

windows-native-receipt:
	@echo "Build the transferable Windows test bundle:"
	@echo "  ./bin/jayotee windows bundle --out build/hey-windows-native-test.zip"
	@echo "On Windows, extract it and double-click RUN-WINDOWS-TEST.cmd"

windows-test-bundle: $(PRODUCT_TOOLS)
	./bin/jayotee windows bundle --out build/hey-windows-native-test.zip
	test/regression_windows_native_test_bundle.sh

.PHONY: bootstrap-boundary-check test-behavioral-gates stage-equivalence-diagnostic stage-equivalence-harness-test
bootstrap-boundary-check: $(BUILD_DIR)/jyt-selfc
	sh test/gate_selfhost_seed_pipeline_no_sidecar.sh

test-behavioral-gates: $(PRODUCT_TOOLS)
	sh test/regression_rc_field_assert.sh
	bash test/gate_flat_memory_web_handler.sh
	sh test/gate_ownership_memory_bounded.sh
	bash test/gate_actor_box_leak.sh
	bash test/gate_tail_loop_forward_no_leak.sh
	BUILD_DIR=$(abspath $(BUILD_DIR))/gate-box-temporary-release bash test/gate_box_temporary_release.sh
	BUILD_DIR=$(abspath $(BUILD_DIR))/gate-regions-corpus bash test/gate_regions_corpus.sh
	JYT_WEB_BOUND_CAPTURE_WORK=$(abspath $(BUILD_DIR))/gate-web-bound-capture bash test/gate_web_bound_capture_isolation.sh
	JYT_WEB_BOUND_RESOURCE_WORK=$(abspath $(BUILD_DIR))/gate-web-bound-resource bash test/gate_web_bound_resource_isolation.sh
	bash test/gate_web_handler_errors.sh
	BUILD_DIR=$(abspath $(BUILD_DIR))/gate-actor-failure-containment bash test/gate_actor_failure_containment.sh
	@if [ "$$(uname -s)" = Darwin ]; then \
		BUILD_DIR=$(abspath $(BUILD_DIR))/gate-value-boundary-sanitiser sh test/gate_value_boundary_sanitiser.sh; \
	fi

.PHONY: seed-fixed-point-gate test-release-feature-gates
seed-fixed-point-gate: $(BOOTSTRAP_BIN) $(JYT_BOOTSTRAP) $(BUILD_DIR)/jyt-toolchain
	@OUT=$$(mktemp -d "$${TMPDIR:-/tmp}/gate-seed-fp.XXXXXX"); \
	  SEED=$(SEED_DIR) OUT="$$OUT" HEYC=$(BUILD_DIR)/jyt-toolchain ruby test/gate_seed_fixed_point.rb; \
	  rc=$$?; rm -rf "$$OUT"; exit $$rc

# L-REL-105: All feature & architectural gates wired into release verification (zero unwired gate_*.{sh,rb}).
test-release-feature-gates: $(PRODUCT_TOOLS)
	ruby test/gate_canonical_checked_returns.rb
	bash test/gate_dockerignore_allowlist.sh
	sh test/gate_ehy_template_not_constant.sh
	sh test/gate_module_cache_invalidation.sh
	sh test/gate_repl_jit_aot_parity.sh
	@OUT=$$(mktemp -d "$${TMPDIR:-/tmp}/gate-sdk-tpa.XXXXXX"); \
	  HEYC=$(BUILD_DIR)/jyt-toolchain OUT="$$OUT" ruby test/gate_sdk_target_profile_archive.rb; \
	  rc=$$?; rm -rf "$$OUT"; exit $$rc
	@OUT=$$(mktemp -d "$${TMPDIR:-/tmp}/gate-user-ann.XXXXXX"); \
	  PIPELINE=$(SELFC_PIPELINE_PRODUCT) HEYC=$(BUILD_DIR)/jyt-toolchain OUT="$$OUT" ruby test/gate_user_annotations_refused.rb; \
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
	test/regression_jyt_native_cache_dispatch.sh \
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
	test/regression_jyt_installer_env_namespace.sh \
	test/regression_installed_jayotee_cache.sh \
	test/regression_jyt_run_canonical_source_dependencies.sh \
	test/regression_htgz_env_isolation.sh \
	test/regression_interpreter_while_contained_condition_cleanup.sh \
	test/regression_l8_product_matrix_capability_coverage.sh \
	test/regression_literal_carrier_take_shape.sh \
	test/regression_v017_json_tensor_bytes.sh \
	test/regression_flat_record_arrays.sh \
	test/regression_unboxed_result_multi_return.sh

test-wired-regressions: $(SMOKE_PREREQ_TOOLS)
	@if [ ! -x bin/jayotee-install ]; then \
		if [ -x "$(BUILD_DIR)/jyt-install" ]; then cp -f "$(BUILD_DIR)/jyt-install" bin/jayotee-install; else $(MAKE) all; fi; \
	fi
	@ruby -e ' \
		require "open3"; require "fileutils"; \
		scripts = ARGV; \
		jobs = Integer(ENV["JYT_REGRESSION_JOBS"] || ENV["JYT_RELEASE_JOBS"] || "8", 10); \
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
