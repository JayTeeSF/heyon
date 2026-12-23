# Hey Container Images

The production-ready container target today is Linux. Runtime and dev images install the Hey distribution under `/opt/hey` and expose the main commands under `/usr/bin`, while the canonical fleet toolchain image builds Hey directly under `/src` for downstream multi-stage application builds.

## Linux Alpine runtime image

Build:

```sh
make docker-linux-runtime
```

Test:

```sh
make docker-linux-test
```

Run:

```sh
docker run --rm hey:0.1.12 --version
docker run --rm hey:0.1.12 --help
```

Because the runtime image has `ENTRYPOINT ["hey"]`, arguments are passed directly to `hey`.

## Linux Alpine dev image

Build:

```sh
make docker-linux-dev
```

Use it when you want `clang`, `lld`, `make`, `hey test`, and native LLVM builds inside the container:

```sh
docker run --rm -it hey-dev:0.1.12
hey test /opt/hey/examples/hello.hey
hey build /opt/hey/examples/hello.hey -o /tmp/hello
/tmp/hello
```

## Linux Alpine `/src` fleet toolchain image

`docker/linux/toolchain/Dockerfile` provides the canonical `/src` Alpine/musl fleet toolchain layout (`WORKDIR /src` with `clang`, `llvm`, `lld`, `musl-dev`, `openssl-dev`, `openssl-libs-static`, `ruby`, `make`, `xz`, and `tar`) used by downstream production application multi-stage `Dockerfile` builds:

```sh
docker build -f docker/linux/toolchain/Dockerfile -t hey-toolchain:0.1.12 .
docker run --rm hey-toolchain:0.1.12 heyon --version
```

Pass `--build-arg JOBS=8` to override the automatic CPU-count parallelism during `./bootstrap --jobs ... release` and `make all`.

## Publishing

`YOUR_ORG` is intentionally a documentation placeholder. Replace it with your own registry owner when publishing:

```sh
DOCKER_IMAGE=ghcr.io/YOUR_ORG/hey:0.1.12 \
DOCKER_DEV_IMAGE=ghcr.io/YOUR_ORG/hey-dev:0.1.12 \
make docker-linux

docker push ghcr.io/YOUR_ORG/hey:0.1.12
docker push ghcr.io/YOUR_ORG/hey-dev:0.1.12
```

For another developer, replace `YOUR_ORG` with their own registry owner.

For multi-arch Linux images, use Docker Buildx:

```sh
docker buildx build \
  --platform linux/amd64,linux/arm64 \
  -f docker/linux/alpine/Dockerfile \
  --target runtime \
  -t ghcr.io/YOUR_ORG/hey:0.1.12 \
  --push .
```

## Windows and macOS

Windows containers require a Windows Hey runtime/distribution and a Windows container host; Linux containers remain the maintained container deployment target.

A normal Docker macOS image is not currently a practical distribution target for Hey. Docker Desktop on macOS runs Linux containers in a VM, so the supported macOS path remains the `darwin-arm64` dist bundle built on an Apple Silicon Mac.

## Devtools/profiling image for Apple Silicon Docker

Build the profiling image for an M3/M-series Mac using the Linux arm64 platform:

```sh
make docker-devtools-arm64
```

Run it against your checkout:

```sh
docker run --rm -it -v "$PWD:/src" -w /src hey-devtools:0.1.12-arm64
```

Inside the container:

```sh
make release-build
bin/subcmds/heyon-workload-benchmarks --ring-nodes 10 --ring-hops 1000 --c10k-clients 500 --1brc-rows 2000
bin/subcmds/heyon-optimized-suite --hot-steps 1000 --ring-nodes 10 --ring-hops 1000 --c10k-clients 500 --1brc-rows 2000
bin/subcmds/heyon-profile-native test/fixtures/workloads/c10k_actor_ping.hey --out build/profile-c10k
```

The image includes `clang`, `llvm`, `valgrind`, `gdb`, `strace`, `hyperfine`, Ruby, and build tools. Linux `perf` may or may not be available depending on the Docker VM/kernel; use callgrind first.
