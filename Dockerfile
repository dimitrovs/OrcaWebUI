# syntax=docker/dockerfile:1.7

ARG UBUNTU_VERSION=24.04
ARG WT_VERSION=4.15.1

FROM ubuntu:${UBUNTU_VERSION} AS builder

ARG WT_VERSION
ARG BUILD_JOBS=2

ENV DEBIAN_FRONTEND=noninteractive \
    CMAKE_BUILD_PARALLEL_LEVEL=${BUILD_JOBS} \
    CMAKE_POLICY_VERSION_MINIMUM=3.5

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
        git \
        ninja-build \
        sudo \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src

# Install the dependencies needed by both the OrcaSlicer dependency build and
# the image build. Keeping these inputs separate from the application tree lets
# Docker reuse the expensive dependency and Wt layers while the UI is edited.
COPY build_linux.sh /src/build_linux.sh
COPY scripts/linux.d /src/scripts/linux.d
RUN chmod 0755 /src/build_linux.sh \
    && /src/build_linux.sh -ur

# build_linux.sh stamps version.inc before it configures dependencies, and that
# file is not part of the deps tree copied below.
COPY version.inc /src/version.inc
COPY cmake/modules /src/cmake/modules
COPY deps /src/deps

# Build the pinned OrcaSlicer dependency set (Boost, TBB, CGAL, OCCT, and the
# static archives needed by libslic3r). The desktop GUI itself is not built.
# Network fetches inside the dependency build can be reset by the remote end;
# retrying in place keeps the dependencies already built in this layer.
RUN --mount=type=cache,target=/src/deps/DL_CACHE \
    git config --global http.version HTTP/1.1 \
    && git config --global http.postBuffer 524288000 \
    && attempt=1; \
    until ./build_linux.sh -dr -j "${BUILD_JOBS}" -- -DSLIC3R_CAD=OFF -DDEP_WXWIDGETS=OFF -DDEP_DATACHANNEL=OFF; do \
        if [ "${attempt}" -ge 5 ]; then exit 1; fi; \
        attempt=$((attempt + 1)); \
        echo "Dependency build failed, retrying (${attempt}/5)"; \
        sleep 10; \
    done

# Build the same Wt release used by the web GUI as static libraries. Disabling
# unused connectors, databases, OpenGL, and PDF backends keeps the runtime
# binary self-contained.
RUN attempt=1; \
    until git clone --depth 1 --branch "${WT_VERSION}" https://github.com/emweb/wt.git /tmp/wt; do \
        if [ "${attempt}" -ge 5 ]; then exit 1; fi; \
        attempt=$((attempt + 1)); \
        rm -rf /tmp/wt; \
        echo "Wt clone failed, retrying (${attempt}/5)"; \
        sleep 10; \
    done \
    && cmake -S /tmp/wt -B /tmp/wt-build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/wt \
        -DCMAKE_PREFIX_PATH=/src/deps/build/OrcaSlicer_dep/usr/local \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_CXX_STANDARD=17 \
        -DSHARED_LIBS=OFF \
        -DCONNECTOR_HTTP=ON \
        -DCONNECTOR_FCGI=OFF \
        -DBUILD_EXAMPLES=OFF \
        -DBUILD_TESTS=OFF \
        -DENABLE_LIBWTTEST=OFF \
        -DENABLE_HARU=OFF \
        -DENABLE_PANGO=OFF \
        -DENABLE_QT4=OFF \
        -DENABLE_QT5=OFF \
        -DENABLE_QT6=OFF \
        -DENABLE_OPENGL=OFF \
        -DENABLE_SSL=OFF \
        -DENABLE_LIBWTDBO=OFF \
        -DENABLE_SQLITE=OFF \
        -DENABLE_POSTGRES=OFF \
        -DENABLE_FIREBIRD=OFF \
        -DENABLE_MYSQL=OFF \
        -DENABLE_MSSQLSERVER=OFF \
    && cmake --build /tmp/wt-build -j "${BUILD_JOBS}" \
    && cmake --install /tmp/wt-build

COPY . .

# Build libslic3r and the Wt executable with the desktop GUI disabled.
RUN cmake -S /src -B /src/build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DDEP_BUILD_DIR=/src/deps/build \
        -DCMAKE_PREFIX_PATH=/src/deps/build/OrcaSlicer_dep/usr/local \
        -DWt_DIR=/opt/wt/lib/cmake/wt \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DSLIC3R_GUI=OFF \
        -DORCA_WEB_GUI=ON \
        -DSLIC3R_STATIC=ON \
        -DSLIC3R_CAD=OFF \
        -DSLIC3R_OPENVDB=OFF \
        -DSLIC3R_PCH=ON \
        -DBUILD_TESTS=OFF \
    && cmake --build /src/build -j "${BUILD_JOBS}" --target OrcaSlicerWeb

RUN mkdir -p /opt/orca-web/bin /opt/orca-web/share/orcaslicer-web \
    && install -m 0755 /src/build/src/webgui/OrcaSlicerWeb /opt/orca-web/bin/OrcaSlicerWeb \
    && install -m 0644 /src/src/webgui/wt_config.xml /opt/orca-web/share/orcaslicer-web/wt_config.xml \
    && cp -a /src/src/webgui/docroot /opt/orca-web/share/orcaslicer-web/docroot \
    && cp -a /src/resources /opt/orca-web/share/orcaslicer-web/resources \
    && cp -a /src/resources/fonts /opt/orca-web/share/orcaslicer-web/fonts \
    && cp -a /src/localization/i18n /opt/orca-web/share/orcaslicer-web/i18n

FROM ubuntu:${UBUNTU_VERSION} AS runtime

ENV DEBIAN_FRONTEND=noninteractive \
    HOME=/config \
    ORCA_WEB_DATA_DIR=/config/orcaslicer-web \
    ORCA_WEB_BACKUP_DIR=/config/orcaslicer-web/backups \
    ORCA_WEB_PROFILE_DIR=/opt/orca-web/share/orcaslicer-web/resources/profiles \
    ORCA_WEB_THREADS=2 \
    ORCA_MCP_ENABLED=1 \
    ORCA_MCP_PORT=13619 \
    PUID=1000 \
    PGID=1000 \
    UMASK=022 \
    TZ=Etc/UTC

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
        nginx \
        openssl \
        passwd \
        tzdata \
        util-linux \
    && rm -rf /var/lib/apt/lists/*

COPY --from=builder /opt/orca-web /opt/orca-web
COPY --from=builder /opt/wt/share/Wt/resources /opt/wt/share/Wt/resources
COPY docker/orca-web.conf /etc/nginx/orca-web.conf
COPY docker/entrypoint.sh /usr/local/bin/orca-web-entrypoint
RUN chmod 0755 /usr/local/bin/orca-web-entrypoint \
    && rm -f /etc/nginx/sites-enabled/default

LABEL org.opencontainers.image.title="OrcaWebUI" \
      org.opencontainers.image.description="Unofficial Web UI fork of OrcaSlicer with the native slicing engine" \
      org.opencontainers.image.source="https://github.com/dimitrovs/OrcaWebUI" \
      org.opencontainers.image.licenses="AGPL-3.0"

VOLUME ["/config"]
EXPOSE 3000 3001
WORKDIR /config
STOPSIGNAL SIGTERM

HEALTHCHECK --interval=30s --timeout=5s --start-period=20s --retries=3 \
    CMD curl -fsS http://127.0.0.1:8080/healthz >/dev/null \
        && curl -fsS http://127.0.0.1:3000/healthz >/dev/null || exit 1

ENTRYPOINT ["/usr/local/bin/orca-web-entrypoint"]
