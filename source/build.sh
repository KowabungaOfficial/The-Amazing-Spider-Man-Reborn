#!/bin/sh
# Builds out/d3d9.dll (the mod) and out/4GB-Patch.exe for 32-bit Windows with MinGW-w64 (i686-w64-mingw32-g++,
# from any OS). Run ./get-deps.sh first, or point IMGUI, MH and SDL at your own copies.
set -e
cd "$(dirname "$0")"; HERE=$(pwd)
IMGUI=${IMGUI:-$HERE/deps/imgui}; MH=${MH:-$HERE/deps/minhook}; SDL=${SDL:-$HERE/deps/sdl3}
[ -f "$IMGUI/imgui.cpp" ] && [ -f "$MH/src/hook.c" ] && [ -f "$SDL/lib/libSDL3.a" ] || { echo "Run ./get-deps.sh first"; exit 1; }
mkdir -p out/obj
CXX="i686-w64-mingw32-g++"
FLAGS="-O2 -std=c++17 -msse2 -mfpmath=sse -mincoming-stack-boundary=2 -fno-strict-aliasing -DNOMINMAX -DWIN32_LEAN_AND_MEAN -DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD -DIMGUI_DISABLE_DEMO_WINDOWS -I$IMGUI -I$IMGUI/backends -I$SDL/include -I$MH/include -Wall -Wno-unused-function -Wno-missing-field-initializers -Wno-invalid-offsetof"
OBJS=""
for f in src/*.cpp $IMGUI/imgui.cpp $IMGUI/imgui_draw.cpp $IMGUI/imgui_tables.cpp $IMGUI/imgui_widgets.cpp $IMGUI/backends/imgui_impl_dx9.cpp $IMGUI/backends/imgui_impl_win32.cpp; do
  o=out/obj/$(basename $f .cpp).o
  if [ ! -f $o ] || [ $f -nt $o ] || [ src/common.h -nt $o ]; then $CXX $FLAGS -c $f -o $o; fi
  OBJS="$OBJS $o"
done
for f in $MH/src/buffer.c $MH/src/hook.c $MH/src/trampoline.c $MH/src/hde/hde32.c; do
  o=out/obj/mh_$(basename $f .c).o
  if [ ! -f $o ]; then i686-w64-mingw32-gcc -O2 -I$MH/include -c $f -o $o; fi
  OBJS="$OBJS $o"
done
$CXX -shared -o out/d3d9.dll $OBJS src/d3d9.def -static -static-libgcc -static-libstdc++ \
  -L$SDL/lib -lSDL3 -lsetupapi -lwinmm -limm32 -lole32 -loleaut32 -lversion -luuid -ladvapi32 -lshell32 -luser32 -lgdi32 -ldwmapi -lpsapi -lcfgmgr32 -lhid -ldxguid \
  -Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,-Map,out/d3d9.map -s
i686-w64-mingw32-gcc -O2 -municode -o out/4GB-Patch.exe tools/laa_patch.c -s
ls -la out/d3d9.dll out/4GB-Patch.exe
