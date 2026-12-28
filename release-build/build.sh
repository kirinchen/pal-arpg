#!/bin/sh
# Builds the Windows (32-bit) executable. Run from the top of the source tree:
#   docker build -t pal-arpg-build release-build
#   mkdir -p out
#   docker run --rm -u "$(id -u):$(id -g)" -e PAL_VERSION=test \
#     -v "$PWD:/src:ro" -v "$PWD/out:/out" pal-arpg-build sh /src/release-build/build.sh
# A git clone needs "git submodule update --init" first.
set -e
cp -r /src/. /tmp/src
cd /tmp/src/3rd/SDL
cmake -B /tmp/sdl-build -S . -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=i686-w64-mingw32-gcc \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=OFF -DSDL_STATIC=ON \
  -DSDL_TEST_LIBRARY=OFF -DCMAKE_INSTALL_PREFIX=/tmp/sdl-out -G "Unix Makefiles"
cmake --build /tmp/sdl-build -j8
cmake --install /tmp/sdl-build
cd /tmp/src/win32
export PKG_CONFIG_PATH=/tmp/sdl-out/lib/pkgconfig
# The version in the window title: $PAL_VERSION, or the VERSION file of a source package
echo "#define PAL_GIT_REVISION \"${PAL_VERSION:-$(cat ../VERSION)}\"" > ../generated.h
make -j8 HOST=i686-w64-mingw32- GENERATED=-DPAL_HAS_GIT_REVISION
i686-w64-mingw32-strip -s sdlpal.exe -o /out/sdlpal-arpg.exe
