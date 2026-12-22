# Kinetix communication service — C++23 / Drogon / TinyORM (QtSql QPSQL) / mqtt_cpp (mTLS MQTT 5) / gRPC.
#
# Ubuntu 24.04 is used because GCC 13 ships full C++23 <expected> alongside Qt 6.4 (with QPSQL),
# gRPC, Protobuf, Boost, OpenSSL 3, and JsonCpp from apt. Drogon is built from a pinned tag in the
# builder stage; TinyORM and mqtt_cpp are fetched at pinned commits by CMake.

FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 AS build

ARG DEBIAN_FRONTEND=noninteractive
ARG DROGON_TAG=v1.9.11

RUN apt-get update && apt-get install --no-install-recommends -y \
        build-essential \
        ca-certificates \
        cmake \
        git \
        libboost-dev \
        libbrotli-dev \
        libc-ares-dev \
        libgrpc++-dev \
        libjsoncpp-dev \
        libprotobuf-dev \
        librange-v3-dev \
        libssl-dev \
        ninja-build \
        pkg-config \
        protobuf-compiler \
        protobuf-compiler-grpc \
        qt6-base-dev \
        uuid-dev \
        zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /deps

RUN git clone --depth 1 --branch "${DROGON_TAG}" --recurse-submodules \
        https://github.com/drogonframework/drogon.git /deps/drogon \
    && cmake -S /deps/drogon -B /deps/drogon-build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_EXAMPLES=OFF \
        -DBUILD_ORM=OFF \
        -DBUILD_CTL=OFF \
        -DBUILD_TESTING=OFF \
        -DBUILD_REDIS=OFF \
        -DBUILD_SQLITE=OFF \
        -DBUILD_POSTGRESQL=OFF \
        -DBUILD_MYSQL=OFF \
    && cmake --build /deps/drogon-build --parallel \
    && cmake --install /deps/drogon-build \
    && rm -rf /deps/drogon /deps/drogon-build

WORKDIR /src

COPY bin ./bin
RUN sh bin/sync-contracts

COPY CMakeLists.txt CMakePresets.json ./
COPY include ./include
COPY src ./src
COPY migrations ./migrations

RUN cmake -S . -B build-docker -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCOMMUNICATION_BUILD_ADAPTERS=ON \
        -DCOMMUNICATION_BUILD_TESTS=OFF \
        -DCOMMUNICATION_WERROR=ON \
    && cmake --build build-docker --parallel

FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 AS final

ARG DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
    && apt-get upgrade -y --no-install-recommends \
    && apt-get install --no-install-recommends -y \
        ca-certificates \
        curl \
        libbrotli1 \
        libc-ares2 \
        libgrpc++1.51t64 \
        libjsoncpp25 \
        libprotobuf32t64 \
        libqt6core6t64 \
        libqt6sql6t64 \
        libqt6sql6-psql \
        libssl3t64 \
        libuuid1 \
        zlib1g \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10001 communication \
    && useradd --system --uid 10001 --gid 10001 --no-create-home communication

WORKDIR /app

COPY --from=build /src/build-docker/src/adapters/kinetix-communication-service /usr/local/bin/kinetix-communication-service
COPY --from=build /src/build-docker/_deps/tinyorm-build/libTinyOrm.so* /usr/local/lib/
COPY --from=build --chown=10001:10001 /src/migrations /app/migrations

RUN ldconfig

USER 10001:10001

EXPOSE 8087

HEALTHCHECK --interval=10s --timeout=5s --start-period=20s --retries=3 \
    CMD sh -c 'curl -fsS "http://127.0.0.1:${COMMUNICATION_HTTP_PORT:-8087}/health/ready" > /dev/null' || exit 1

ENTRYPOINT ["kinetix-communication-service"]
