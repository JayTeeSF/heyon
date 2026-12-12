# syntax=docker/dockerfile:1

# Developer/profiling image. Intended for Apple Silicon Macs through
# `docker build --platform linux/arm64 ...` and for Linux hosts.
#
# trixie, not bookworm: Hey emits opaque-pointer LLVM IR (`ptr`) and LLVM >= 16
# `memory(read)` attributes; bookworm ships LLVM 14 and fails on both. trixie's
# clang/lld are >= 19 (and its glibc >= 2.41 declares the posix_spawn _np extensions
# natively). The `-opaque-pointers` flag cannot be used instead: it was removed
# in LLVM 16, so a fixed flag breaks on newer hosts.
FROM debian:trixie-slim

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      bash ca-certificates make build-essential ruby clang lld llvm \
      libssl-dev pkg-config \
      valgrind gdb strace time hyperfine procps perl jq git \
 && (apt-get install -y --no-install-recommends linux-perf || true) \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .
RUN rm -rf build dist .hey \
 && JYT_LLVM_CC=clang make release-build \
 && ./bin/jayotee --version

ENV PATH="/src/bin:/src/build/release:/src/build:${PATH}"
CMD ["bash"]
