# syntax=docker/dockerfile:1

ARG ALPINE_VERSION=3.23

FROM alpine:${ALPINE_VERSION} AS build
RUN apk add --no-cache build-base openssl-dev openssl clang lld llvm linux-headers
WORKDIR /src
COPY . .
RUN rm -rf dist build .hey \
 && mkdir -p build \
 && cc -O2 -std=c11 bootstrap.c -o build/bootstrap \
 && HEY_LLVM_CC=clang ./build/bootstrap release \
 && HEY_LLVM_CC=clang make dist-host \
 && dist_dir="$(find dist -mindepth 1 -maxdepth 1 -type d -name 'hey-*' | sort | tail -n 1)" \
 && test -n "$dist_dir" \
 && mkdir -p /out/hey \
 && cp -R "$dist_dir"/. /out/hey/

FROM alpine:${ALPINE_VERSION} AS runtime
RUN apk add --no-cache openssl && adduser -D -h /home/hey hey
COPY --from=build /out/hey /opt/hey
RUN mkdir -p /usr/bin/subcmds \
 && ln -sf /opt/hey/bin/heyon /usr/bin/heyon \
 && ln -sf /opt/hey/bin/subcmds/heyon-benchmark-examples /usr/bin/subcmds/heyon-benchmark-examples \
 && ln -sf /opt/hey/bin/subcmds/heyon-perf-report /usr/bin/subcmds/heyon-perf-report \
 && ln -sf /opt/hey/bin/subcmds/heyon-concurrency-benchmark /usr/bin/subcmds/heyon-concurrency-benchmark \
 && ln -sf /opt/hey/bin/subcmds/heyon-actor-throughput-benchmark /usr/bin/subcmds/heyon-actor-throughput-benchmark \
 && ln -sf /opt/hey/bin/subcmds/heyon-workload-benchmarks /usr/bin/subcmds/heyon-workload-benchmarks \
 && ln -sf /opt/hey/bin/subcmds/heyon-profile-native /usr/bin/subcmds/heyon-profile-native \
 && ln -sf /opt/hey/bin/subcmds/heyon-optimized-suite /usr/bin/subcmds/heyon-optimized-suite
WORKDIR /work
USER hey
ENTRYPOINT ["hey"]
CMD ["--help"]

FROM alpine:${ALPINE_VERSION} AS dev
RUN apk add --no-cache build-base ruby bash xz openssl-dev openssl clang lld llvm linux-headers
COPY --from=build /out/hey /opt/hey
RUN mkdir -p /usr/bin/subcmds \
 && ln -sf /opt/hey/bin/heyon /usr/bin/heyon \
 && ln -sf /opt/hey/bin/subcmds/heyon-benchmark-examples /usr/bin/subcmds/heyon-benchmark-examples \
 && ln -sf /opt/hey/bin/subcmds/heyon-perf-report /usr/bin/subcmds/heyon-perf-report \
 && ln -sf /opt/hey/bin/subcmds/heyon-concurrency-benchmark /usr/bin/subcmds/heyon-concurrency-benchmark \
 && ln -sf /opt/hey/bin/subcmds/heyon-actor-throughput-benchmark /usr/bin/subcmds/heyon-actor-throughput-benchmark \
 && ln -sf /opt/hey/bin/subcmds/heyon-workload-benchmarks /usr/bin/subcmds/heyon-workload-benchmarks \
 && ln -sf /opt/hey/bin/subcmds/heyon-profile-native /usr/bin/subcmds/heyon-profile-native \
 && ln -sf /opt/hey/bin/subcmds/heyon-optimized-suite /usr/bin/subcmds/heyon-optimized-suite
WORKDIR /work
CMD ["sh"]
