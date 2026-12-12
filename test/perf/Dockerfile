# Performance image: test/perf/base.Dockerfile's image (BASE_IMAGE) with this
# tree's client and benchmarks on top, built in the same Debian release so the
# client links against the libraries the base ships. Built by
# .github/workflows/perf.yml; test/perf/README.md has the local recipe.

ARG BASE_IMAGE
# perl: meson resolves the Perl test runner of test/unit at configure time
ARG BUILD_DEPS="\
    build-essential \
    libedit-dev \
    libfuse3-dev \
    libgcrypt20-dev \
    meson \
    ninja-build \
    perl \
    pkgconf \
    "

FROM debian:13.8-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS build

ARG BUILD_DEPS
ENV BUILD_DEPS=$BUILD_DEPS

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
&&  apt-get install --yes --no-install-recommends $BUILD_DEPS

WORKDIR /netatalk-client-code
COPY cmdline/ ./cmdline/
COPY common/ ./common/
COPY contrib/ ./contrib/
COPY control/ ./control/
COPY daemon/ ./daemon/
COPY discovery/ ./discovery/
COPY fuse/ ./fuse/
COPY include/ ./include/
COPY lib/ ./lib/
COPY test/ ./test/
COPY meson_options.txt .
COPY meson.build .
RUN rm -rf build

# Release, as the server's perf image; -g adds the symbols perf resolves and
# changes no generated code; libdir=lib is where entrypoint.sh's nm looks.
RUN meson setup build \
    -Dbuildtype=release \
    -Dc_args=-g \
    -Denable-docs=false \
    -Denable-fuse=true \
    -Dlibdir=lib \
    -Dwith-testsuite=true \
    -Dzeroconf=disabled \
&&  meson compile -C build

RUN meson install --destdir=/staging/ -C build \
&&  install -m 0755 build/test/perf/afp_pipeline /staging/usr/local/bin/ \
&&  test -x /staging/usr/local/bin/afpfsd \
&&  test -x /staging/usr/local/bin/vfs_lantest

FROM ${BASE_IMAGE} AS deploy

# tc delays the loopback link for a run that asks for it; ethtool, ip and
# tc make and shape the pipeline suite's link, and ping measures it.
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
&&  apt-get install --yes --no-install-recommends \
    ethtool \
    iproute2 \
    iputils-ping \
&&  rm -rf /var/lib/apt/lists/*

COPY --from=build /staging/ /
# The loader's cache gains the client's library.
RUN ldconfig
COPY test/perf/entrypoint.sh /entrypoint_perf.sh

ENTRYPOINT ["/bin/sh", "/entrypoint_perf.sh"]
