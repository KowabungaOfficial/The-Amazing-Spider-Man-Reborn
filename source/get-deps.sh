#!/bin/sh
# Downloads the three libraries the build uses into deps/: Dear ImGui 1.91.9b (MIT), MinHook (BSD 2-clause)
# and SDL 3.4.22 (zlib). SDL is built here as a small 32-bit static library with only its controller parts, because
# its ready-made MinGW download has the DLL only: that needs cmake (3.16 or newer) and ninja or make.
set -e
cd "$(dirname "$0")"; mkdir -p deps; cd deps
if [ ! -f imgui/imgui.cpp ]; then
  git clone -q --branch v1.91.9b --depth 1 https://github.com/ocornut/imgui.git imgui
fi
if [ ! -f minhook/src/hook.c ]; then
  git clone -q https://github.com/TsudaKageyu/minhook.git minhook
  git -C minhook checkout -q 6c159f4e551edaff1bc00b4dd267fa53bfabca74
fi
if [ ! -f sdl3/lib/libSDL3.a ]; then
  [ -f SDL/CMakeLists.txt ] || git clone -q --branch release-3.4.22 --depth 1 https://github.com/libsdl-org/SDL.git SDL
  cat > mingw32.cmake <<'EOT'
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86)
set(CMAKE_C_COMPILER i686-w64-mingw32-gcc)
set(CMAKE_CXX_COMPILER i686-w64-mingw32-g++)
set(CMAKE_RC_COMPILER i686-w64-mingw32-windres)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOT
  cmake -S SDL -B sdl3-build -DCMAKE_TOOLCHAIN_FILE="$(pwd)/mingw32.cmake" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$(pwd)/sdl3" -DSDL_STATIC=ON -DSDL_SHARED=OFF -DSDL_TESTS=OFF -DSDL_TEST_LIBRARY=OFF \
    -DSDL_EXAMPLES=OFF -DSDL_INSTALL_DOCS=OFF -DSDL_AUDIO=OFF -DSDL_VIDEO=OFF -DSDL_GPU=OFF -DSDL_RENDER=OFF \
    -DSDL_CAMERA=OFF -DSDL_DIALOG=OFF -DSDL_TRAY=OFF -DSDL_POWER=OFF
  cmake --build sdl3-build --target install -j 4
fi
echo "deps ready"
