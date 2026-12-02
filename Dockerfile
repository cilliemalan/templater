# syntax=docker/dockerfile:1
#
# The builder runs on the build machine's own platform and cross-compiles for
# the target, so building the arm64 image needs no emulation:
#
#   docker buildx build --platform linux/amd64,linux/arm64 -t templater .
#
# The final image holds the static binary, an empty /cache, and nothing else.

FROM --platform=$BUILDPLATFORM debian:13-slim AS builder
ARG TARGETARCH
RUN set -eu; \
    case "$TARGETARCH" in \
        amd64) triplet=x86_64-linux-gnu ;; \
        arm64) triplet=aarch64-linux-gnu ;; \
        *) echo "unsupported architecture: $TARGETARCH" >&2; exit 1 ;; \
    esac; \
    if [ "$(dpkg --print-architecture)" = "$TARGETARCH" ]; then \
        compilers="gcc g++"; \
    else \
        compilers="gcc-$triplet g++-$triplet"; \
        dpkg --add-architecture "$TARGETARCH"; \
    fi; \
    apt-get update; \
    apt-get install -y --no-install-recommends \
        ca-certificates cmake git make file $compilers \
        "libc6-dev:$TARGETARCH" "libssl-dev:$TARGETARCH" \
        "zlib1g-dev:$TARGETARCH" "libzstd-dev:$TARGETARCH"; \
    rm -rf /var/lib/apt/lists/*; \
    echo "$triplet" >/triplet

WORKDIR /src
COPY . .
RUN set -eu; \
    triplet=$(cat /triplet); \
    cmake -S . -B /build \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR="${triplet%%-*}" \
        -DCMAKE_C_COMPILER="$triplet-gcc" \
        -DCMAKE_CXX_COMPILER="$triplet-g++" \
        -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
        -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
        -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
        -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY \
        -DCMAKE_FIND_ROOT_PATH=/usr \
        -DBUILD_TESTING=OFF; \
    cmake --build /build --target templater --parallel "$(nproc)"; \
    "$triplet-strip" -o /templater /build/templater; \
    sh test/static-check.sh /templater; \
    mkdir -m 0700 /cache

FROM scratch
COPY --from=builder /templater /templater
COPY --from=builder --chown=65532:65532 /cache /cache
USER 65532:65532
VOLUME /cache
EXPOSE 3000
ENTRYPOINT ["/templater"]
