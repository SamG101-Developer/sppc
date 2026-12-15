#!/bin/sh
# Builds and tests sppc for musl, inside Alpine: Alpine's gcc and
# libgcc are built for musl, where a glibc host's musl-gcc wrapper
# links glibc's libgcc. The crash reporter walks the stack with
# libunwind there, built here and linked in, so the shipped
# library needs only musl. Leaves it in dist/.
#
# Usage, from the source tree, on a host of the target's arch:
#   docker run --rm --security-opt seccomp=unconfined -v "$PWD:/src" -w /src \
#     alpine:<tag>@<digest> sh tools/musl_build.sh
# (podman alike). seccomp is off because Docker's default profile
# refuses io_uring, which would leave the ring untested. CI runs
# the container itself rather than as a job container: GitHub runs
# JavaScript actions (checkout, upload-artifact) in an Alpine
# container only on x64 runners.

set -eu

LIBUNWIND=https://github.com/libunwind/libunwind/releases/download/v1.8.3/libunwind-1.8.3.tar.gz
LIBUNWIND_SHA256=be30d910e67f58d82e753231f1357f326a1a088acf126b21ff77e60aab19b90b

apk add --no-cache build-base linux-headers py3-pip
pip install --break-system-packages --root-user-action=ignore "cmake>=4.1"

# Alpine's libunwind.a is not position-independent, so cannot go
# into a shared library. Only local unwinding is used: the rest is
# off, compressed debug info (liblzma) included.
wget -q -O /tmp/libunwind.tar.gz "$LIBUNWIND"
echo "$LIBUNWIND_SHA256  /tmp/libunwind.tar.gz" | sha256sum -c -
mkdir /tmp/libunwind
tar -xzf /tmp/libunwind.tar.gz -C /tmp/libunwind --strip-components=1
(
  cd /tmp/libunwind
  ./configure --prefix=/opt/libunwind --disable-shared --enable-static --with-pic \
    --disable-minidebuginfo --disable-zlibdebuginfo --disable-coredump --disable-ptrace \
    --disable-setjmp --disable-tests --disable-documentation
  make -j"$(nproc)" install
)

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/opt/libunwind
cmake --build build --config Release --parallel
ctest --test-dir build --build-config Release --output-on-failure --parallel "$(nproc)"

mkdir -p dist
cp build/libsppc.so dist/
if readelf -d dist/libsppc.so | grep -q 'NEEDED.*unwind'; then
  echo "::error::libsppc.so still needs libunwind"
  exit 1
fi
ls -l dist
