# syntax=docker/dockerfile:1

# Canonical /src Alpine/musl fleet toolchain image layout shared by the 6 production apps.
ARG ALPINE_VERSION=3.23

FROM alpine:${ALPINE_VERSION} AS base

RUN apk add --no-cache \
      bash \
      build-base \
      ca-certificates \
      clang \
      coreutils \
      curl \
      file \
      git \
      gzip \
      linux-headers \
      lld \
      llvm \
      make \
      mariadb-dev \
      musl-dev \
      openssl \
      openssl-dev \
      openssl-libs-static \
      patchelf \
      pkgconf \
      postgresql-dev \
      ruby \
      sqlite \
      sqlite-dev \
      sqlite-static \
      tar \
      xz \
      zstd

WORKDIR /src

FROM base AS toolchain
COPY . .

ENV CC=clang \
    HEY_LLVM_CC=clang \
    HEY_ROOT=/src \
    HEY_STDLIB_PATH=/src/stdlib \
    HEY_COMPILER_BUILD_DIR=/src/build \
    QEMU_STACK_SIZE=536870912 \
    PATH="/src/bin:${PATH}"

ARG JOBS=

RUN rm -rf build dist .hey bootstrap \
 && jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}" \
 && clang -O2 -std=c11 bootstrap.c -o bootstrap \
 && ./bootstrap --jobs "$jobs" release \
 && make -j"$jobs" all \
 && mkdir -p /src/include \
 && cp -f /src/runtime/hey_native_abi.h /src/include/hey_native_abi.h \
 && cp -f /src/runtime/hey_brand.h /src/include/hey_brand.h \
 && ln -sf /src/bin/heyon /usr/local/bin/heyon \
 && ln -sf /src/bin/heyon-selfc /usr/local/bin/heyon-selfc \
 && ln -sf /src/bin/heyon-compile /usr/local/bin/heyon-compile \
 && ln -sf /src/bin/heyon-package /usr/local/bin/heyon-package \
 && expected_version="$(if [ -f VERSION ]; then tr -d '[:space:]' < VERSION; else ./bin/subcmds/heyon-version current; fi)" \
 && test -n "$expected_version" \
 && test "$(heyon --version)" = "$expected_version" \
 && test -f /src/include/hey_native_abi.h \
 && test ! -L /src/include/hey_native_abi.h \
 && test -f /src/include/hey_brand.h \
 && test ! -L /src/include/hey_brand.h \
 && test -f /usr/include/sqlite3.h \
 && command -v readelf >/dev/null

CMD ["sh"]
