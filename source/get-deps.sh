#!/bin/sh
# Downloads the three libraries the build uses into deps/: Dear ImGui 1.91.9b (MIT), MinHook (BSD 2-clause)
# and SDL 2.32.10 for MinGW (zlib).
set -e
cd "$(dirname "$0")"; mkdir -p deps; cd deps
if [ ! -f imgui/imgui.cpp ]; then
  git clone -q --branch v1.91.9b --depth 1 https://github.com/ocornut/imgui.git imgui
fi
if [ ! -f minhook/src/hook.c ]; then
  git clone -q https://github.com/TsudaKageyu/minhook.git minhook
  git -C minhook checkout -q 6c159f4e551edaff1bc00b4dd267fa53bfabca74
fi
if [ ! -f SDL2-2.32.10/i686-w64-mingw32/lib/libSDL2.a ]; then
  curl -sSL -o sdl.tar.gz https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.tar.gz
  echo "83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2  sdl.tar.gz" | sha256sum -c -
  tar xzf sdl.tar.gz && rm sdl.tar.gz
fi
echo "deps ready"
