# aarch64 cross-compiler for move-display-d (the Move is aarch64 Linux).
FROM debian:bookworm-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      gcc-aarch64-linux-gnu libc6-dev-arm64-cross make ca-certificates \
 && rm -rf /var/lib/apt/lists/*
ENV CROSS_PREFIX=aarch64-linux-gnu-
