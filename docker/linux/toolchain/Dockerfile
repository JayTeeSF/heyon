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
      pkgconf \
      postgresql-dev \
      ruby \
      ruby-etc \
      ruby-json \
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
    JYT_LLVM_CC=clang \
    JYT_ROOT=/src \
    JYT_STDLIB_PATH=/src/stdlib \
    JYT_COMPILER_BUILD_DIR=/src/build \
    QEMU_STACK_SIZE=536870912 \
    PATH="/src/bin:${PATH}"

ARG JOBS=

RUN rm -rf build dist .hey bootstrap \
 && jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}" \
 && clang -O2 -std=c11 bootstrap.c -o bootstrap \
 && ./bootstrap --jobs "$jobs" release \
 && make -j"$jobs" all \
 && mkdir -p /src/include \
 && ln -sf /src/runtime/jyt_native_abi.h /src/include/jyt_native_abi.h \
 && ln -sf /src/bin/jayotee /usr/local/bin/jayotee \
 && ln -sf /src/bin/jayotee-selfc /usr/local/bin/jayotee-selfc \
 && ln -sf /src/bin/jayotee-compile /usr/local/bin/jayotee-compile \
 && ln -sf /src/bin/jayotee-package /usr/local/bin/jayotee-package \
 && expected_version="$(if [ -f VERSION ]; then tr -d '[:space:]' < VERSION; else ./bin/subcmds/jayotee-version current; fi)" \
 && test -n "$expected_version" \
 && test "$(jayotee --version)" = "$expected_version" \
 && test -f /src/include/jyt_native_abi.h \
 && test -f /usr/include/sqlite3.h \
 && command -v readelf >/dev/null

CMD ["sh"]
