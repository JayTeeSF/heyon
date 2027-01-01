# syntax=docker/dockerfile:1

# Universal Debian 12 (glibc 2.36) builder for Linux slim hermetic Heyon SDK tarballs (arm64 & x64).
# Uses LLVM 16 (opaque pointers) + patchelf so resulting SDK binaries and user-built binaries
# run natively on bare Debian 12+, Ubuntu 24.04+, Fedora, Arch, and GitHub Actions runners.
FROM debian:bookworm-slim AS base

RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential \
      ca-certificates \
      clang-16 \
      curl \
      file \
      git \
      gzip \
      lld-16 \
      llvm-16 \
      make \
      patchelf \
      pkg-config \
      ruby \
      sqlite3 \
      libsqlite3-dev \
      libssl-dev \
      tar \
      xz-utils \
      zstd \
 && rm -rf /var/lib/apt/lists/* \
 && ln -sf /usr/bin/clang-16 /usr/local/bin/clang \
 && ln -sf /usr/bin/clang++-16 /usr/local/bin/clang++ \
 && ln -sf /usr/bin/llc-16 /usr/local/bin/llc \
 && ln -sf /usr/bin/lld-16 /usr/local/bin/lld \
 && ln -sf /usr/bin/ld.lld-16 /usr/local/bin/ld.lld \
 && ln -sf /usr/bin/opt-16 /usr/local/bin/opt \
 && ln -sf /usr/bin/llvm-ar-16 /usr/local/bin/llvm-ar \
 && ln -sf /usr/bin/llvm-dlltool-16 /usr/local/bin/llvm-dlltool \
 && ln -sf /usr/bin/llvm-objdump-16 /usr/local/bin/llvm-objdump

WORKDIR /src

FROM base AS slim-sdk
COPY . .

ENV CC=clang \
    HEY_LLVM_CC=clang \
    HEY_THINLTO_CC=clang \
    HEY_THINLTO_AR=llvm-ar \
    HEY_ROOT=/src \
    HEY_STDLIB_PATH=/src/stdlib \
    HEY_COMPILER_BUILD_DIR=/src/build \
    PATH="/src/bin:/usr/local/bin:${PATH}"

ARG JOBS=

RUN rm -rf build dist .hey bootstrap \
 && jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}" \
 && clang -O2 -std=c11 bootstrap.c -o bootstrap \
 && ./bootstrap --jobs "$jobs" release \
 && make -j"$jobs" all \
 && expected_version="$(if [ -f VERSION ]; then tr -d '[:space:]' < VERSION; else ./bin/subcmds/heyon-version current; fi)" \
 && test "$(./bin/heyon --version)" = "$expected_version"

RUN jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}" \
 && make -j"$jobs" dist-sdk-slim

CMD ["sh"]
