# The arena in one image, built like the blog's (apps/blog/deploy/docker/Dockerfile): Ubuntu 26.04's
# packages, FlatBuffers from source, every test run during the build. ship.sh builds it from the files
# git knows of:
#
#   git ls-files -z -co --exclude-standard | tar --null -T - -c | docker build -f apps/arena/deploy/Dockerfile -
#
# The image holds the server with arena.sql and the page (arena-www) next to it; the config is the
# host's (compose.yaml).

FROM ubuntu:26.04 AS build
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      g++ cmake ninja-build pkg-config \
      libboost-dev libboost-filesystem-dev libboost-json-dev libboost-url-dev libssl-dev libpq-dev \
      libyaml-cpp-dev libutfcpp-dev catch2 libargon2-dev libqrencode-dev libreadline-dev libcurl4-openssl-dev libjemalloc-dev \
    && rm -rf /var/lib/apt/lists/*
# FlatBuffers (flatc and the static library), the version Arch has: Ubuntu's 23.5 is older
ADD https://github.com/google/flatbuffers/archive/refs/tags/v25.12.19.tar.gz /tmp/flatbuffers.tar.gz
RUN tar -xzf /tmp/flatbuffers.tar.gz -C /tmp \
    && cmake -S /tmp/flatbuffers-25.12.19 -B /tmp/flatbuffers-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
         -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DFLATBUFFERS_BUILD_TESTS=OFF \
    && cmake --build /tmp/flatbuffers-build --target install \
    && rm -rf /tmp/flatbuffers*
COPY . /src
WORKDIR /src
# The tests run against this image's libraries; the database ones are skipped (no database here).
RUN cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DEXAMPLES=0 \
    && cmake --build build \
    && ctest --test-dir build --output-on-failure

FROM ubuntu:26.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libboost-filesystem1.90.0 libboost-json1.90.0 libboost-url1.90.0 libssl3t64 libpq5 \
      libyaml-cpp0.8 libargon2-1 libqrencode4 libreadline8t64 libcurl4t64 libjemalloc2 ca-certificates \
    && rm -rf /var/lib/apt/lists/*
# Its own uid, not the blog's: the two share the host
RUN groupadd --system --gid 2001 arena \
    && useradd --system --uid 2001 --gid arena --home-dir /var/lib/arena --create-home --shell /usr/sbin/nologin arena

# arena.yaml's defaults find arena.sql and arena-www next to the binary, the working directory
COPY --from=build /src/build/bin/arena /src/build/bin/arena.sql /opt/arena/bin/
COPY --from=build /src/build/bin/arena-www /opt/arena/bin/arena-www
RUN ! ldd /opt/arena/bin/arena | grep 'not found'

USER arena
WORKDIR /opt/arena/bin
ENTRYPOINT ["/opt/arena/bin/arena", "/etc/arena/arena.yaml"]
