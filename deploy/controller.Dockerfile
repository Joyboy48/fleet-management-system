# Fleet controller image: build with CMake, run as an unprivileged user.
# Build context: repository root (see docker-compose.yml).

# ── Build ────────────────────────────────────────────────────────────────────
FROM ubuntu:24.04 AS build
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        g++ make cmake pkg-config libssh-dev nlohmann-json3-dev libsqlite3-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY controller/ controller/
RUN cmake -S controller -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --target controller -j"$(nproc)"

# ── Web UI ───────────────────────────────────────────────────────────────────
FROM node:22-alpine AS ui
WORKDIR /ui
COPY dashboard/package.json dashboard/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY dashboard/ ./
RUN npm run build

# ── Runtime ──────────────────────────────────────────────────────────────────
FROM ubuntu:24.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        libssh-4 libsqlite3-0 ca-certificates curl jq openssh-client \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --uid 10001 --create-home --shell /usr/sbin/nologin fleet

# The controller finds its files relative to its own binary:
#   /app/controller/controller, /app/controller/data, /app/monitoring, /app/dashboard/dist
WORKDIR /app
COPY --from=build /src/build/controller /app/controller/controller
COPY controller/config/ /app/controller/config/
COPY --from=ui /ui/dist /app/dashboard/dist
COPY deploy/runbooks.json deploy/chaos.json /app/deploy/
COPY deploy/bin/ /usr/local/bin/
RUN chmod 755 /usr/local/bin/fleet-*
RUN mkdir -p /app/controller/data /app/monitoring \
    && chown fleet:fleet /app/controller/data /app/monitoring

USER fleet
EXPOSE 8000
HEALTHCHECK --interval=5s --timeout=3s --start-period=5s --retries=10 \
    CMD curl -fsS http://127.0.0.1:8000/health >/dev/null || exit 1
ENTRYPOINT ["/app/controller/controller"]
