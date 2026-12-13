# The 32-bit ARM build's container (docs/port/VITA.md): GCC for armhf and the emulator that runs what it makes.
FROM debian:trixie-slim
RUN dpkg --add-architecture armhf && apt-get update && apt-get install -y --no-install-recommends \
    cmake ninja-build git python3 make gdb-multiarch file \
    gcc g++ libc6-dev \
    gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf libc6-dev:armhf libstdc++6:armhf \
    qemu-user \
    && rm -rf /var/lib/apt/lists/*
