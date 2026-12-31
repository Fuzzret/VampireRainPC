#!/bin/bash
# Makes the Linux setup download for players: VampireRainSetup and what it needs
# to build the game from a disc image on a PC with nothing else installed.
#
#   ./make_setup.sh <version> [--jobs <n>]        such as 0.3.8 or 0.3.8-beta1
#
# Creates dist/VampireRainRecomp-Linux-Setup-<version>.tar.gz. Run build.sh first:
# this uses the source it downloads to deps/ and the decrypted executable in
# work/. (The executable is only used to generate the headers this project's own
# code is compiled against. No game code goes into the download.)
#
# Everything is compiled with Zig's Clang for an old C library, so the result
# runs on systems older than this one. That needs, besides build.sh's packages,
# the headers SDL is built with. On Fedora:
#   sudo dnf install xz libX11-devel libXext-devel libXrandr-devel \
#     libXcursor-devel libXi-devel libXfixes-devel libXScrnSaver-devel \
#     libXtst-devel libxkbcommon-devel wayland-devel wayland-protocols-devel \
#     mesa-libEGL-devel mesa-libGLES-devel mesa-libgbm-devel libdrm-devel \
#     pipewire-devel pulseaudio-libs-devel alsa-lib-devel dbus-devel \
#     systemd-devel libdecor-devel
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
ROOT=$PWD DEPS=$PWD/deps DIST=$PWD/dist
VERSION=${1:-} JOBS=$(nproc)
fail() { printf '\n\033[31mERROR: %s\033[0m\n' "$1" >&2; exit 1; }
[[ $VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+(-beta[0-9]+)?$ ]] || fail "usage: ./make_setup.sh <x.y.z or x.y.z-betaN> [--jobs <n>]"
[ "${2:-}" != --jobs ] || JOBS=$3
NAME=VampireRainRecomp-Linux-Setup-$VERSION
STAGE=$DIST/$NAME FILES=$DIST/$NAME/setup_files BUILD=$DIST/setup_build_linux
LOGS=$BUILD/logs
# The C library the programs are built for. (The shader compiler, which
# Microsoft builds, needs 2.38: setup says so on older systems.)
TARGET=x86_64-linux-gnu.2.28

ZIG_VERSION=0.17.1
ZIG_URL=https://ziglang.org/download/$ZIG_VERSION/zig-x86_64-linux-$ZIG_VERSION.tar.xz
ZIG_SHA256=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
SDL_VERSION=3.4.22
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-$SDL_VERSION.tar.gz
SDL_SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427

step() { printf '\033[36m%s\033[0m\n' "$1"; }
# Runs functions at once, each with its output in a file that is shown if it
# fails, and stops if any did. (Bash ignores "set -e" in anything followed by
# "||", so they have to run in the background for it to work.)
together() {
    local pids=() names=() failed= p i
    for p in "$@"; do
        names+=("$LOGS/${p// /-}.log")
        ( set -e; $p ) > "${names[-1]}" 2>&1 &
        pids+=($!)
    done
    for i in "${!pids[@]}"; do
        wait "${pids[$i]}" || { failed=1; tail -n 30 "${names[$i]}"; echo "All messages: ${names[$i]}"; }
    done
    [ -z "$failed" ] || fail "building the setup failed"
}

for f in deps/XenonRecomp/XenonUtils/ppc_context.h deps/FFmpeg/libavcodec/wmaprodec.c deps/imgui/imgui.cpp deps/dxc-linux/lib/libdxcompiler.so \
         deps/vkd3d-proton/build/include/vkd3d_d3d12.h work/default_dec.xex; do
    [ -f "$f" ] || fail "$f is missing. Run build.sh first."
done
for t in cmake ninja meson xz pkg-config; do command -v $t > /dev/null || fail "$t was not found"; done
pkg-config --exists x11 xext xrandr xcursor xi xfixes xscrnsaver xtst xkbcommon wayland-client wayland-protocols egl gbm libdrm libpipewire-0.3 libpulse alsa dbus-1 libudev libdecor-0 ||
    fail "SDL's headers are missing; see the top of make_setup.sh"

# ---------------------------------------------------------------------------
step "[1/5] Compiler and SDL"
# ---------------------------------------------------------------------------
mkdir -p "$BUILD/bin" "$LOGS" "$DEPS"
unpack() { # folder url sha256
    local dir=$DEPS/$1 file=$BUILD/${2##*/}
    [ "$(cat "$dir/.sha256" 2> /dev/null)" != "$3" ] || return 0
    echo "$3  $file" | sha256sum -c --quiet 2> /dev/null || curl -sSfL -o "$file" "$2"
    echo "$3  $file" | sha256sum -c --quiet || return 1
    [ ! -e "$dir" ] || { echo "$dir holds another version. Move it away or delete it, and run this again."; return 1; }
    mkdir -p "$dir"
    tar -xf "$file" -C "$dir" --strip-components=1
    echo "$3" > "$dir/.sha256"
}
get() { case $1 in zig) unpack zig-linux $ZIG_URL $ZIG_SHA256 ;; sdl) unpack SDL3 $SDL_URL $SDL_SHA256 ;; esac; }
together "get zig" "get sdl"
export ZIG_GLOBAL_CACHE_DIR=$BUILD/cache ZIG_LOCAL_CACHE_DIR=$BUILD/cache
for t in "cc cc -target $TARGET" "c++ c++ -target $TARGET" "ar ar" "ranlib ranlib"; do
    printf '#!/bin/sh\nexec "%s/zig-linux/zig" %s "$@"\n' "$DEPS" "${t#* }" > "$BUILD/bin/${t%% *}"
    chmod +x "$BUILD/bin/${t%% *}"
done
CMAKE=(cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$BUILD/bin/cc" -DCMAKE_CXX_COMPILER="$BUILD/bin/c++"
       -DCMAKE_AR="$BUILD/bin/ar" -DCMAKE_RANLIB="$BUILD/bin/ranlib" -DCMAKE_LINK_DEPENDS_USE_LINKER=OFF)
XR=$DEPS/XenonRecomp

# ---------------------------------------------------------------------------
step "[2/5] Recompiler, disc tool, SDL and vkd3d-proton"
# ---------------------------------------------------------------------------
# This system's headers without its C library's, which are for its own version.
HEADERS=$BUILD/headers
rm -rf "$HEADERS"
mkdir -p "$HEADERS"
for h in X11 xkbcommon pulse alsa libdrm EGL GLES GLES2 GLES3 GL KHR gbm.h libudev.h drm drm.h drm_mode.h; do
    [ ! -e "/usr/include/$h" ] || ln -s "/usr/include/$h" "$HEADERS/"
done
for h in /usr/include/wayland-*.h; do ln -s "$h" "$HEADERS/"; done
# One share of the processor each.
SHARE=$(((JOBS + 2) / 3))
recompiler() {
    "${CMAKE[@]}" -S "$XR" -B "$BUILD/xr" -DCMAKE_CXX_FLAGS="-include cstdlib" -DCMAKE_EXE_LINKER_FLAGS=-s
    ninja -j $SHARE -C "$BUILD/xr" XenonRecomp
}
tool() {
    "${CMAKE[@]}" -S tools/vr_tool -B "$BUILD/tool" -DXENONRECOMP_DIR="$XR" -DCMAKE_EXE_LINKER_FLAGS=-s
    ninja -j $SHARE -C "$BUILD/tool"
}
sdl() {
    # It loads the system's libraries (X11, Wayland, PipeWire...) when it runs.
    "${CMAKE[@]}" -S "$DEPS/SDL3" -B "$BUILD/sdl" -DCMAKE_INSTALL_PREFIX="$BUILD/sdl-installed" -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_C_FLAGS="-isystem $HEADERS" -DCMAKE_SHARED_LINKER_FLAGS=-s -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF \
        -DSDL_X11=ON -DSDL_WAYLAND=ON -DSDL_PIPEWIRE=ON -DSDL_PULSEAUDIO=ON -DSDL_ALSA=ON -DSDL_DEPS_SHARED=ON -DSDL_IBUS=OFF
    ninja -j $SHARE -C "$BUILD/sdl" install
    local d
    for d in VIDEO_DRIVER_X11 VIDEO_DRIVER_WAYLAND AUDIO_DRIVER_PIPEWIRE AUDIO_DRIVER_PULSEAUDIO AUDIO_DRIVER_ALSA VIDEO_VULKAN; do
        grep -rqE "#define SDL_$d +1" "$BUILD/sdl/include-config-release" || { echo "SDL was built without $d"; return 1; }
    done
}
vkd3d() {
    [ -f "$BUILD/vkd3d/build.ninja" ] || (cd "$DEPS/vkd3d-proton" && CC="$BUILD/bin/cc" CXX="$BUILD/bin/c++" AR="$BUILD/bin/ar" meson setup --buildtype release -Dc_link_args=-s -Dcpp_link_args=-s "$BUILD/vkd3d")
    ninja -j $SHARE -C "$BUILD/vkd3d" libs/d3d12/libvkd3d-proton-d3d12.so libs/d3d12core/libvkd3d-proton-d3d12core.so
}
together recompiler tool sdl vkd3d

# ---------------------------------------------------------------------------
step "[3/5] Headers of the recompiled code"
# ---------------------------------------------------------------------------
# Made here the way setup makes them, whatever options build.sh last ran with.
GEN=$BUILD/gen
XENONRECOMP=$BUILD/xr/XenonRecomp/XenonRecomp
generate() {
    rm -rf "$GEN"
    mkdir -p "$GEN/work" "$GEN/recomp_out"
    cp work/default_dec.xex config/*.toml "$XR/XenonUtils/ppc_context.h" "$GEN/work/"
    sed -i 's/\r$//' "$GEN"/work/*.toml "$GEN/work/ppc_context.h"
    (cd "$GEN" && "$XENONRECOMP" work/vampirerain.toml work/ppc_context.h)
}
together generate

# ---------------------------------------------------------------------------
step "[4/5] This project's code, as libraries, and the setup program"
# ---------------------------------------------------------------------------
runtime() { # CPU level, in Zig's spelling
    "${CMAKE[@]}" -S runtime -B "$BUILD/$1" -DVR_SETUP_LIBS=ON -DVR_VERSION="$VERSION" -DVR_ARCH="$1" -DCMAKE_EXE_LINKER_FLAGS=-s \
        -DRECOMP_DIR="$GEN/recomp_out" -DXENONRECOMP_DIR="$XR" -DFFMPEG_DIR="$DEPS/FFmpeg" -DIMGUI_DIR="$DEPS/imgui" \
        -DVKD3D_DIR="$DEPS/vkd3d-proton" -DDXC_DIR="$DEPS/dxc-linux" -DSDL3_DIR="$BUILD/sdl-installed/lib/cmake/SDL3" \
        -DVULKAN_HEADERS="$DEPS/vkd3d-proton/khronos/Vulkan-Headers/include" | tee "$BUILD/$1.txt"
    grep -q "Direct3D 12 renderer: vkd3d-proton" "$BUILD/$1.txt"
    ninja -j $SHARE -C "$BUILD/$1"
}
program() {
    "${CMAKE[@]}" -S tools/setup/linux -B "$BUILD/setup" -DVR_VERSION="$VERSION" -DIMGUI_DIR="$DEPS/imgui" -DCMAKE_EXE_LINKER_FLAGS=-s \
        -DSDL3_DIR="$BUILD/sdl-installed/lib/cmake/SDL3"
    ninja -j $SHARE -C "$BUILD/setup"
}
together "runtime x86_64_v2" "runtime x86_64_v3" program

# ---------------------------------------------------------------------------
step "[5/5] Packing"
# ---------------------------------------------------------------------------
rm -rf "$STAGE"
mkdir -p "$FILES"/{config,include,lib/x86_64_v2,lib/x86_64_v3,licenses,tools,zig/lib/libc/include}
cp "$BUILD/setup/VampireRainSetup" "$STAGE/"
sed "s/\r$//; s/@VERSION@/$VERSION/" tools/setup/linux/README.txt > "$STAGE/README.txt"
cp "$XENONRECOMP" "$BUILD/tool/vr_tool" "$BUILD/x86_64_v2/VampireRainRelay" "$FILES/tools/"
cp "$GEN"/work/*.toml "$FILES/config/"
cp README.md "$FILES/"
for arch in x86_64_v2 x86_64_v3; do cp "$BUILD/$arch"/{libvr_runtime,libimgui,libffmpeg_xma}.a "$FILES/lib/$arch/"; done
cp -L "$BUILD/sdl-installed/lib/libSDL3.so.0" "$BUILD/vkd3d/libs/d3d12/libvkd3d-proton-d3d12.so" "$BUILD/vkd3d/libs/d3d12core/libvkd3d-proton-d3d12core.so" \
    "$DEPS/dxc-linux/lib/libdxcompiler.so" "$FILES/lib/"
echo "$TARGET" > "$FILES/lib/target.txt"
cp "$GEN/work/ppc_context.h" "$FILES/include/"
sed 's/\r$//' runtime/src/guest_checks.h > "$FILES/include/guest_checks.h"
for h in ppc_config.h ppc_context.h ppc_recomp_shared.h; do sha1sum "$GEN/recomp_out/$h" | cut -d' ' -f1 > "$FILES/include/$h.sha1"; done
cp -r "$XR/thirdparty/simde" "$FILES/include/simde"
rm -rf "$FILES/include/simde/.git"

# The compiler, without what setup doesn't use (other systems' C libraries).
Z=$DEPS/zig-linux
cp "$Z/zig" "$Z/LICENSE" "$FILES/zig/"
for d in "$Z"/lib/*; do
    case ${d##*/} in libc | docs | init | fuzzer* | libtsan) ;; *) cp -r "$d" "$FILES/zig/lib/" ;; esac
done
cp -r "$Z/lib/libc/glibc" "$FILES/zig/lib/libc/"
cp -r "$Z"/lib/libc/include/{generic-glibc,any-linux-any,x86-linux-any,x86-linux-gnu} "$FILES/zig/lib/libc/include/"
[ ! -d "$Z/lib/libc/include/x86_64-linux-gnu" ] || cp -r "$Z/lib/libc/include/x86_64-linux-gnu" "$FILES/zig/lib/libc/include/"

L=$FILES/licenses
license() { sed 's/\r$//' "$2" > "$L/$1.txt"; }
license VampireRainRecomp LICENSE
license Xenia runtime/third_party/xenia/LICENSE
license XenonRecomp "$XR/LICENSE.md"
license FFmpeg-LGPL-2.1 "$DEPS/FFmpeg/COPYING.LGPLv2.1"
license DearImGui "$DEPS/imgui/LICENSE.txt"
license simde "$XR/thirdparty/simde/COPYING"
license fmt "$XR/thirdparty/fmt/LICENSE"
license tomlplusplus "$XR/thirdparty/tomlplusplus/LICENSE"
license xxHash "$XR/thirdparty/xxHash/LICENSE"
license tiny-AES-c "$XR/thirdparty/tiny-AES-c/unlicense.txt"
license libmspack-LGPL-2.1 "$XR/thirdparty/libmspack/libmspack/COPYING.LIB"
license SDL "$DEPS/SDL3/LICENSE.txt"
license vkd3d-proton-LGPL-2.1 "$DEPS/vkd3d-proton/COPYING"
license Zig "$Z/LICENSE"
license libcxx "$Z/lib/libcxx/LICENSE.TXT"
for f in "$DEPS"/dxc-linux/LICEN[SC]E*; do license "DXC-$(basename "$f" .txt)" "$f"; done
commit() { git -C "$DEPS/$1" rev-parse HEAD; }
cat > "$L/README.txt" <<EOF
Third-party software in this download:

- Zig $ZIG_VERSION (with Clang, LLD, libc++, and glibc's headers): the compiler in
  setup_files/zig, without the parts setup doesn't use. https://ziglang.org
- DirectX Shader Compiler: libdxcompiler.so, from
  https://github.com/microsoft/DirectXShaderCompiler
- vkd3d-proton (LGPL 2.1), at commit $(commit vkd3d-proton):
  libvkd3d-proton-*.so. https://github.com/HansKristian-Work/vkd3d-proton
- SDL $SDL_VERSION (zlib license): libSDL3.so.0. https://libsdl.org
- XenonRecomp (MIT), at commit $(commit XenonRecomp), with this
  project's patches/xenonrecomp.patch. It and vr_tool contain fmt, toml++, xxHash,
  tiny-AES-c and libmspack (LGPL 2.1). https://github.com/hedge-dev/XenonRecomp
- simde (MIT): headers in include/simde.
- Xenia's GPU definitions and shader interpreter (BSD), inside libvr_runtime.a.
- Dear ImGui (MIT): libimgui.a, and in the setup program.
  https://github.com/ocornut/imgui
- FFmpeg (LGPL 2.1), Xenia's fork with the XMA decoder: libffmpeg_xma.a, from
  https://github.com/xenia-project/FFmpeg at commit $(commit FFmpeg).

This project's source, with the scripts that build all of this, is at
https://github.com/Fuzzret/VampireRainPC (version $VERSION). To use a changed version
of an LGPL library, replace its file in setup_files/lib and run setup again.
EOF

# Safety check: nothing from the game.
bad=$(find "$STAGE" -type f \( -iname '*.xex' -o -iname '*.iso' -o -iname '*.ico' -o -iname '*.dds' -o -iname '*.png' -o -iname '*.ppm' -o -iname '*.log' \
    -o -iname '*.cso' -o -iname '*.vrs' -o -iname '*.vrp' -o -iname '*.wav' -o -iname '*.opb' -o -iname '*.dpb' -o -iname '*.tpb' \
    -o -name 'ppc_recomp*.cpp' -o -name 'ppc_func_mapping*' -o -name VampireRain \))
[ -z "$bad" ] || fail "not packing, these files don't belong in the download:
$bad"
# Nothing may need a newer system than intended (libdxcompiler.so does).
for f in "$STAGE/VampireRainSetup" "$FILES"/tools/* "$FILES"/lib/lib{SDL3,vkd3d}*; do
    newest=$(objdump -T "$f" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -n 1)
    [ "$(printf '%s\nGLIBC_%s\n' "$newest" "${TARGET##*gnu.}" | sort -V | tail -n 1)" = "GLIBC_${TARGET##*gnu.}" ] || fail "$f needs $newest"
done
chmod -R u+rwX,go+rX "$STAGE"
tar -C "$DIST" --owner=0 --group=0 -cf - "$NAME" | { if command -v pigz > /dev/null; then pigz -9; else gzip -9; fi; } > "$DIST/$NAME.tar.gz"
echo "Made $DIST/$NAME.tar.gz ($(($(stat -c %s "$DIST/$NAME.tar.gz") / 1000000)) MB)"
echo "SHA-256: $(sha256sum "$DIST/$NAME.tar.gz" | cut -d' ' -f1)"
echo "To test it, run $STAGE/VampireRainSetup. The folder $BUILD can be deleted."
