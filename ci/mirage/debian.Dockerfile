# Build image for the Debian, Ubuntu and AppImage packages (ci/mirage/build.sh): the base
# release with ci/ubuntu-depends.sh, GTest and any EXTRA packages installed, as upstream's
# build-linux.yml and build-appimage.yml install them in every job. The apt lists stay: packaging
# checks the DEB dependencies with apt-cache.
ARG BASE
FROM ${BASE}
ARG EXTRA=""
WORKDIR /deps
COPY setup.sh ubuntu-depends.sh ci/
RUN apt-get update -qq \
    && apt-get install -qq --yes ca-certificates git \
    && bash -eux ci/ubuntu-depends.sh \
    && if [ -n "$EXTRA" ]; then apt-get install -qq --yes $EXTRA; fi \
    && cd /usr/src/gtest && cmake . && make && cp lib/*.a /usr/lib \
    && ln -sf /usr/lib/libgtest.a /usr/local/lib/libgtest.a \
    && ln -sf /usr/lib/libgtest_main.a /usr/local/lib/libgtest_main.a
