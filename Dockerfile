# Match GitHub Actions CI (ubuntu-latest → Ubuntu 24.04 / noble).
# Dependencies (pp-cpp-common / -crypto / -amp, and pp-cpp-core's card for pp-client) come via FetchContent pins in
# cmake/.
FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        ca-certificates \
        git \
        cmake \
        libcap2-bin \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

# Build identity (cmake/GenBuildInfo.cmake; docs/contracts/NODE_METRICS.md): the build context has no .git, so
# release.yml passes the version, commit and tag. Without them a node reports <project>-dev and "unknown".
ARG PP_LEDGER_RELEASE_VERSION=""
ARG PP_BUILD_COMMIT=""
ARG PP_BUILD_TAG=""

RUN cmake -S . -B build \
      -DCMAKE_BUILD_TYPE=Release \
      -DPP_LEDGER_BUILD_HTTP=ON \
      -DPP_LEDGER_BUILD_TESTS=OFF \
    && cmake --build build -j"$(nproc)" \
    && strip \
        build/app/pp-beacon \
        build/app/pp-relay \
        build/app/pp-miner \
        build/app/pp-client \
        build/app/pp-http \
    && setcap cap_net_admin+p build/app/pp-beacon \
    && setcap cap_net_admin+p build/app/pp-relay \
    && setcap cap_net_admin+p build/app/pp-miner

FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

# curl: the HEALTHCHECK (and probes from `docker compose exec`).
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
    && rm -rf /var/lib/apt/lists/*

# The nodes carry CAP_NET_ADMIN as permitted only (setcap above): a container cannot raise the host's
# UDP buffer cap (net.core.rmem_max lives in the host's network namespace), so a node granted the
# capability (compose: cap_add NET_ADMIN) makes it effective for sizing its socket alone; without
# it, the node starts all the same and gets what the host allows (CONFIGURATION.md § udpBufferBytes).
COPY --from=builder \
    /src/build/app/pp-beacon \
    /src/build/app/pp-relay \
    /src/build/app/pp-miner \
    /src/build/app/pp-client \
    /src/build/app/pp-http \
    /usr/local/bin/

# A non-root user owns the data directory; a named volume mounted there takes its ownership.
RUN useradd --system --uid 10001 --home-dir /data --shell /usr/sbin/nologin pp \
    && mkdir -p /data && chown pp:pp /data
USER pp
WORKDIR /data
VOLUME /data

# Container defaults (docs/ops/CONFIGURATION.md § Environment): the work directory is the volume,
# and logs go to stderr only (the log driver collects them).
ENV PP_LEDGER_WORK_DIR=/data \
    PP_LEDGER_LOG_FILE=none

# The nodes stop cleanly on SIGTERM (what `docker stop` sends).
STOPSIGNAL SIGTERM
# Liveness over the node's own RPC (nodes have no HTTP): a node writes its address to
# /data/listen.multiaddr when it listens. A pp-http container overrides this (deploy/compose.yml).
HEALTHCHECK --interval=15s --timeout=5s --start-period=30s --retries=3 \
    CMD ["pp-client", "--host-file", "/data/listen.multiaddr", "health"]

# Select a role at runtime: pp-beacon, pp-relay, pp-miner, pp-http (see deploy/README.md).
CMD ["pp-client", "--help"]
