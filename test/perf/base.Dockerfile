# Base of the performance image, built once per pinned netatalk commit and
# version of this file: the netatalk Debian testsuite image BASE_IMAGE, built
# with EXTRA_MESON_ARGS=-Dbuildtype=release, plus the newest SQLite and the
# packages every run needs. test/perf/Dockerfile puts each PR's client on top.

ARG BASE_IMAGE

FROM debian:13.8-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS sqlite

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
&&  apt-get install --yes --no-install-recommends \
    build-essential \
    ca-certificates \
    curl \
    openssl

WORKDIR /sqlite-code

# The newest SQLite release, built as netatalk's Alpine perf image builds it;
# the loader searches its library directory before Debian's.
ADD https://sqlite.org/download.html download.html
RUN product=$(grep -m 1 -E '^PRODUCT,[0-9.]+,[0-9]{4}/sqlite-autoconf-[0-9]+\.tar\.gz,' download.html) \
&&  curl -fsS -o sqlite.tar.gz "https://sqlite.org/$(echo "$product" | cut -d , -f 3)" \
&&  test "$(openssl dgst -sha3-256 -r sqlite.tar.gz | cut -d ' ' -f 1)" = "$(echo "$product" | cut -d , -f 5)" \
&&  tar -xzf sqlite.tar.gz --strip-components=1 \
&&  CFLAGS="-O2 -fstack-clash-protection -Wformat -Werror=format-security \
        -DSQLITE_ENABLE_FTS3_PARENTHESIS \
        -DSQLITE_ENABLE_COLUMN_METADATA \
        -DSQLITE_SECURE_DELETE \
        -DSQLITE_ENABLE_UNLOCK_NOTIFY \
        -DSQLITE_ENABLE_RTREE \
        -DSQLITE_ENABLE_GEOPOLY \
        -DSQLITE_USE_URI \
        -DSQLITE_ENABLE_DBSTAT_VTAB \
        -DSQLITE_SOUNDEX \
        -DSQLITE_MAX_VARIABLE_NUMBER=250000" \
    LDFLAGS="-Wl,--as-needed,-O1,--sort-common -Wl,-z,pack-relative-relocs" \
    ./configure \
        --prefix=/usr/local \
        --libdir="/usr/local/lib/$(gcc -print-multiarch)" \
        --enable-threadsafe \
        --disable-readline \
        --enable-session \
        --enable-fts3 \
        --enable-fts4 \
        --enable-fts5 \
        --soname=legacy \
&&  make -j"$(nproc)" \
&&  make install DESTDIR=/staging

FROM ${BASE_IMAGE}

COPY --from=sqlite /staging/usr/local/lib/ /usr/local/lib/

# fuse3 and libedit2 for the client, samba and cifs-utils for the SMB share,
# the rest for the profile; the ldd fails unless afpd loads the SQLite above.
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
&&  apt-get install --yes --no-install-recommends \
    binutils \
    cifs-utils \
    fuse3 \
    libc6-dbg \
    libedit2 \
    linux-perf \
    perl \
    procps \
    samba \
&&  rm -rf /var/lib/apt/lists/* \
&&  ldconfig \
&&  ldd /usr/local/sbin/afpd | grep -F 'libsqlite3.so.0 => /usr/local/lib/'

ADD https://raw.githubusercontent.com/brendangregg/FlameGraph/41fee1f99f9276008b7cd112fca19dc3ea84ac32/stackcollapse-perf.pl /opt/FlameGraph/stackcollapse-perf.pl
ADD https://raw.githubusercontent.com/brendangregg/FlameGraph/41fee1f99f9276008b7cd112fca19dc3ea84ac32/flamegraph.pl /opt/FlameGraph/flamegraph.pl
RUN chmod 0755 /opt/FlameGraph/stackcollapse-perf.pl /opt/FlameGraph/flamegraph.pl
