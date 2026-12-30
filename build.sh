#!/bin/bash
# Vampire Rain (Xbox 360) - PC builder for Linux
#
# Builds the Linux version from your own copy of the game disc, like build.ps1
# does on Windows. Nothing from the game is included in this repository.
#
#   ./build.sh [--iso "/path/to/Vampire Rain (USA, Europe).iso"]
#
# Options:
#   --iso <path>       Disc image. Without it, a single .iso in this folder is
#                      used, or the game files already extracted.
#   --arch <level>     x86-64-v3 (default, AVX2) or x86-64-v2
#   --recomp-opt <set> safe (default), full or off; see build.ps1
#   --force            Extract and recompile the game again
#   --jobs <n>         Compile this many files at once (default: all threads)
#
# On Bazzite, run it in a container of the system's own Fedora version:
#   distrobox create -n vr -i fedora:$(rpm -E %fedora) && distrobox enter vr
# The game then runs outside the container too. (Built on a newer system than
# the one it runs on, it wouldn't start: its C library is too old.)
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
ROOT=$PWD

ISO= ARCH=x86-64-v3 OPT=safe FORCE= JOBS=$(nproc)
while [ $# -gt 0 ]; do
    case $1 in
        --iso) ISO=$(readlink -f "$2"); shift ;;
        --arch) ARCH=$2; shift ;;
        --recomp-opt) OPT=$2; shift ;;
        --jobs) JOBS=$2; shift ;;
        --force) FORCE=1 ;;
        *) sed -n '2,21s/^# \{0,1\}//p' "$0"; exit 1 ;;
    esac
    shift
done

EXPECTED_SHA1=9c88712627ff06629f061ac01271d0320d336961
GAME="$ROOT/Vampire Rain (USA, Europe)"
DEPS=$ROOT/deps WORK=$ROOT/work
# Apart from the Windows builder's folders, so both can use one copy.
TOOLS=$ROOT/tools/build-linux BUILD=$ROOT/runtime/build-linux
RECOMP=$ROOT/recomp_out

# As in build.ps1.
XENONRECOMP=ddd128bcca99fe8bfbb99bea583c972351fa6ace
FFMPEG=15ece0882e8d5875051ff5b73c5a8326f7cee9f5
IMGUI=1ddd7ee13d12cf2663ca175141e38398fab39711
# Direct3D 12 on Vulkan (LGPL), and Microsoft's shader compiler.
VKD3D=f5210c14b390d2d8000f5d234a3e4d97b3e6d415
DXC_URL=https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.10.2611/linux_dxc_2026_11_25.x86_x64.tar.gz
DXC_SHA256=71ee050836a94a9086dd8dfae37c7aa82e7bec55743f4601c3c38d6fb648f005

STEP=0
step() { STEP=$((STEP + 1)); printf '\n\033[36m[%d/8] %s\033[0m\n' $STEP "$1"; }
info() { echo "      $1"; }
fail() { printf '\n\033[31mERROR: %s\033[0m\n' "$1" >&2; exit 1; }
# Runs a command with its output in a file, shown only if it fails.
quietly() {
    local what=$1 log=$ROOT/work/build.log; shift
    "$@" > "$log" 2>&1 || { tail -n 40 "$log"; fail "$what failed (all messages: $log)"; }
}

step "Checking build tools"
missing=
for t in git cmake ninja clang clang++ ld.lld meson python3 curl sha256sum patchelf; do command -v $t > /dev/null || missing+=" $t"; done
command -v glslang > /dev/null || command -v glslangValidator > /dev/null || missing+=" glslang"
command -v widl > /dev/null || command -v widl-stable > /dev/null || command -v x86_64-w64-mingw32-widl > /dev/null || missing+=" widl"
pkg-config --atleast-version=3.4 sdl3 2> /dev/null || missing+=" SDL3(3.4 or newer)"
if [ -n "$missing" ]; then
    echo "On Fedora: sudo dnf install git cmake ninja-build clang lld meson python3 patchelf glslang wine-devel mingw64-headers SDL3-devel pkgconf"
    fail "not found:$missing"
fi
mkdir -p "$DEPS" "$WORK"
info "$(clang --version | head -n 1)"

step "Finding the disc image"
if [ -z "$ISO" ] && { [ ! -f "$GAME/default.xex" ] || [ -n "$FORCE" ]; }; then
    shopt -s nullglob nocaseglob; found=("$ROOT"/*.iso); shopt -u nullglob nocaseglob
    [ ${#found[@]} = 1 ] && ISO=${found[0]}
    [ -n "$ISO" ] || [ -f "$GAME/default.xex" ] || fail "no disc image: put your Vampire Rain .iso in this folder or use --iso"
fi
[ -z "$ISO" ] || [ -f "$ISO" ] || fail "disc image not found: $ISO"
info "${ISO:-game files already extracted}"

step "Fetching third-party source"
fetch() { # name url commit [submodules]
    local dir=$DEPS/$1
    if [ "$(git -C "$dir" rev-parse HEAD 2> /dev/null)" = "$3" ] && [ -e "$dir/.git" ]; then info "$1 already downloaded"; return; fi
    [ ! -e "$dir" ] || fail "deps/$1 holds another version. Move it away or delete it, and run this again."
    info "Downloading $1 (${3:0:10})"
    git init --quiet "$dir"
    git -C "$dir" config core.autocrlf false
    git -C "$dir" remote add origin "$2"
    quietly "Downloading $1" git -C "$dir" fetch --quiet --depth 1 origin "$3"
    quietly "Checking out $1" git -C "$dir" checkout --quiet FETCH_HEAD
    [ -z "${4:-}" ] || quietly "Downloading $1's submodules" git -C "$dir" submodule update --init --recursive --depth 1
}
fetch XenonRecomp https://github.com/hedge-dev/XenonRecomp.git $XENONRECOMP submodules
fetch FFmpeg https://github.com/xenia-project/FFmpeg.git $FFMPEG
fetch imgui https://github.com/ocornut/imgui.git $IMGUI
fetch vkd3d-proton https://github.com/HansKristian-Work/vkd3d-proton.git $VKD3D submodules
if [ ! -f "$DEPS/dxc-linux/lib/libdxcompiler.so" ]; then
    info "Downloading the DirectX shader compiler"
    curl -sSfL -o "$WORK/dxc.tar.gz" "$DXC_URL"
    echo "$DXC_SHA256  $WORK/dxc.tar.gz" | sha256sum -c --quiet || fail "the shader compiler's download is damaged"
    mkdir -p "$DEPS/dxc-linux"
    tar -xzf "$WORK/dxc.tar.gz" -C "$DEPS/dxc-linux"
    rm "$WORK/dxc.tar.gz"
fi
XR=$DEPS/XenonRecomp PATCH=$ROOT/patches/xenonrecomp.patch
if ! git -C "$XR" apply --check --reverse --ignore-whitespace "$PATCH" 2> /dev/null; then
    git -C "$XR" apply --ignore-whitespace --whitespace=nowarn "$PATCH" || fail "patches/xenonrecomp.patch doesn't apply to deps/XenonRecomp"
fi

step "Building the recompiler, the setup tool and vkd3d-proton"
CMAKE=(cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++)
quietly "Configuring XenonRecomp" "${CMAKE[@]}" -S "$XR" -B "$TOOLS/XenonRecomp"
quietly "Building XenonRecomp" ninja -j "$JOBS" -C "$TOOLS/XenonRecomp" XenonRecomp
XRBIN=$(find "$TOOLS/XenonRecomp" -name XenonRecomp -type f -perm -u+x | head -n 1)
[ -n "$XRBIN" ] || fail "XenonRecomp was not produced"
quietly "Configuring vr_tool" "${CMAKE[@]}" -S tools/vr_tool -B "$TOOLS/vr_tool" -DXENONRECOMP_DIR="$XR"
quietly "Building vr_tool" ninja -j "$JOBS" -C "$TOOLS/vr_tool"
VRTOOL=$TOOLS/vr_tool/vr_tool
[ -f "$DEPS/vkd3d-proton/build/build.ninja" ] || (cd "$DEPS/vkd3d-proton" && quietly "Configuring vkd3d-proton" meson setup --buildtype release build)
quietly "Building vkd3d-proton" ninja -j "$JOBS" -C "$DEPS/vkd3d-proton/build"

step "Extracting the game files"
XEX=$GAME/default.xex
if [ -n "$ISO" ] && { [ ! -f "$XEX" ] || [ -n "$FORCE" ]; }; then
    "$VRTOOL" extract "$ISO" "$GAME" || fail "Extracting the disc image failed"
fi
[ -f "$XEX" ] || fail "default.xex is missing - is this a Vampire Rain disc image?"
[ "$("$VRTOOL" sha1 "$XEX" | tr -d '\r\n ')" = $EXPECTED_SHA1 ] || fail "this isn't the supported version of Vampire Rain (the USA/Europe release)"
info "default.xex matches the supported version"

step "Decrypting the game executable"
if [ ! -f "$WORK/default_dec.xex" ] || [ -n "$FORCE" ] || [ "$XEX" -nt "$WORK/default_dec.xex" ]; then
    "$VRTOOL" decrypt "$XEX" "$WORK/default_dec.xex" || fail "Decrypting default.xex failed"
fi
cp config/switch_tables.toml "$WORK/"
# Code patches (mods/code, see the README).
CODE=default_dec.xex
if compgen -G "$ROOT/mods/code/*.txt" > /dev/null; then
    CODE=default_mod.xex
    "$VRTOOL" patch "$WORK/default_dec.xex" "$WORK/$CODE" "$ROOT/mods/code" || fail "Applying the code patches in mods/code failed"
else
    rm -f "$WORK/default_mod.xex"
fi
# Which registers the recompiler keeps in local variables (see build.ps1).
case $OPT in
    off) most=false rest=false ;;
    safe) most=true rest=false ;;
    full) most=true rest=true ;;
    *) fail "--recomp-opt is off, safe or full" ;;
esac
sed -E -e "s/^\s*file_path\s*=.*/file_path = \"$CODE\"/" \
    -e "s/^\s*(skip_msr|(ctr|xer|reserved|cr)_as_local)\s*=\s*(true|false)\s*$/\1 = $most/" \
    -e "s/^\s*(non_(argument|volatile)_as_local)\s*=\s*(true|false)\s*$/\1 = $rest/" \
    config/vampirerain.toml | tr -d '\r' > "$WORK/vampirerain.toml"

step "Recompiling the game code (PowerPC -> C++)"
inputs=$(cat "$WORK/$CODE" "$WORK/vampirerain.toml" "$WORK/switch_tables.toml" "$PATCH" "$XRBIN" | sha256sum)
if [ -z "$FORCE" ] && [ -f "$RECOMP/ppc_recomp_shared.h" ] && [ "$(cat "$RECOMP/.inputs-linux" 2> /dev/null)" = "$inputs" ]; then
    info "Generated code is up to date"
else
    mkdir -p "$RECOMP"
    quietly "XenonRecomp" "$XRBIN" "$WORK/vampirerain.toml" "$XR/XenonUtils/ppc_context.h"
    # Hooks that end up under a [section] of the config are ignored silently.
    for hook in $(grep -v '^\s*#' "$WORK/vampirerain.toml" | grep -oP '\bname\s*=\s*"\K\w+' | sort -u); do
        grep -qF "$hook(" "$RECOMP"/ppc_recomp.*.cpp || fail "the hook $hook from config/vampirerain.toml is not in the generated code"
    done
    echo "$inputs" > "$RECOMP/.inputs-linux"
fi

step "Building the game (this takes a while the first time)"
quietly "Configuring the game" "${CMAKE[@]}" -S runtime -B "$BUILD" -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DVR_ARCH="$ARCH" \
    -DRECOMP_DIR="$RECOMP" -DXENONRECOMP_DIR="$XR" -DFFMPEG_DIR="$DEPS/FFmpeg" -DIMGUI_DIR="$DEPS/imgui" \
    -DVKD3D_DIR="$DEPS/vkd3d-proton" -DDXC_DIR="$DEPS/dxc-linux"
grep -q "Direct3D 12 renderer: vkd3d-proton" "$WORK/build.log" || fail "the Direct3D 12 renderer was left out; see $WORK/build.log"
quietly "Building the game" ninja -j "$JOBS" -C "$BUILD"

# The libraries it needs go with it, so that it runs outside a container.
mkdir -p lib
cp "$DEPS"/vkd3d-proton/build/libs/d3d12core/libvkd3d-proton-d3d12core.so "$DEPS"/vkd3d-proton/build/libs/d3d12/libvkd3d-proton-d3d12.so \
    "$DEPS/dxc-linux/lib/libdxcompiler.so" lib/
cp -L "$(ldd "$BUILD/VampireRain" | awk '$1 == "libSDL3.so.0" { print $3 }')" lib/libSDL3.so.0
cp "$BUILD/VampireRain" VampireRain.new
patchelf --set-rpath '$ORIGIN/lib' VampireRain.new
mv VampireRain.new VampireRain # also while the old one is running

printf '\n\033[32mDone.\033[0m\nStart the game with ./VampireRain in this folder.\nSaves and settings are kept in the "userdata" folder.\n'
