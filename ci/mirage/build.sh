#!/bin/sh
# Builds and tests one of mirage's Linux packages in docker, for .github/workflows/mirage.yml:
#
#   ci/mirage/build.sh <target> <out-dir>     (from the source checkout)
#
# Targets: fedora-<release>, debian-<codename>, ubuntu-<codename>, appimage. Each builds in an image
# of its release that has the build dependencies installed (ci/mirage/*.Dockerfile), so a build
# installs nothing. With MIRAGE_IMAGE_CACHE, a registry repository such as
# ghcr.io/zakius/mirage-cache, the image's layers come from there, and with
# MIRAGE_IMAGE_CACHE_WRITE=1 they are saved there too. ccache keeps its files in MIRAGE_CCACHE_DIR
# (default ~/.cache/mirage-ci/ccache/<target>).
set -eu

target=$1
mkdir -p "$2"
out=$(realpath "$2")
ccache_dir=$(realpath -m "${MIRAGE_CCACHE_DIR:-$HOME/.cache/mirage-ci/ccache/$target}")
mkdir -p "$ccache_dir"

# build_image <Dockerfile> <base image> [extra packages]
build_image() {
    cache_args=
    if [ -n "${MIRAGE_IMAGE_CACHE:-}" ]; then
        ref=$MIRAGE_IMAGE_CACHE:$target
        cache_args="--load --cache-from type=registry,ref=$ref"
        if [ "${MIRAGE_IMAGE_CACHE_WRITE:-}" = 1 ]; then
            cache_args="$cache_args --cache-to type=registry,ref=$ref,mode=max"
        fi
    fi
    # shellcheck disable=SC2086 # cache_args holds several options
    docker build --pull --tag "mirage-ci-$target" --file "ci/mirage/$1.Dockerfile" \
        --build-arg "BASE=$2" --build-arg "EXTRA=${3:-}" $cache_args ci
}

# run_build <command>...: runs in the target's image as the calling user, with the target's ccache
run_build() {
    docker run --rm --user "$(id -u):$(id -g)" --env HOME=/tmp \
        --volume "$PWD:/src" --workdir /src --volume "$ccache_dir:/ccache" \
        --env CCACHE_DIR=/ccache --env CCACHE_BASEDIR=/src --env CCACHE_MAXSIZE=500M \
        --env CCACHE_COMPILERCHECK=content --env CCACHE_SLOPPINESS=pch_defines,time_macros \
        --env BUILD_CCACHE=ON --env BUILD_PCH=ON \
        "mirage-ci-$target" "$@"
}

case $target in
fedora-*)
    build_image fedora "fedora:${target#fedora-}"
    rm -rf build rpm
    run_build sh -c './ci/fedora-build.sh && ./ci/tests.sh'
    cp rpm/*.rpm "$out"
    ;;
debian-* | ubuntu-*)
    build_image debian "${target%%-*}:${target#*-}"
    rm -rf build deb
    run_build bash -c './ci/ubuntu-build.sh && ./ci/tests.sh'
    cp deb/*.deb "$out"
    ;;
appimage)
    build_image debian debian:bookworm "curl file patchelf qt6-wayland"
    rm -rf build-appimage
    run_build ./ci/appimage-build.sh
    cp build-appimage/output/*.AppImage "$out"
    ;;
*)
    echo "Unknown target: $target" >&2
    exit 2
    ;;
esac

ls -l "$out"
