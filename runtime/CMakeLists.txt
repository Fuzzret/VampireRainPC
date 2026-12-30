cmake_minimum_required(VERSION 3.20)
project(VampireRainRuntime LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Build with Clang (clang-cl on Windows). The recompiled code uses Clang builtins and attributes.")
endif()

set(RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../recomp_out" CACHE PATH "XenonRecomp output folder")
set(XENONRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../XenonRecomp" CACHE PATH "XenonRecomp source folder (provides simde)")
set(VR_ARCH "x86-64-v3" CACHE STRING "CPU level for the generated code (x86-64-v2 for CPUs without AVX2)")

# The release this is, for the updater. Empty in builds from source, which
# then never look for updates.
set(VR_VERSION "" CACHE STRING "Release version (x.y.z), set by make_setup.ps1")

# For make_setup.ps1: build only the project's own code, as static libraries
# without any game code. The setup program links them with the game code it
# recompiles on the player's PC.
option(VR_SETUP_LIBS "Build libraries for the setup program instead of the game" OFF)

if(NOT EXISTS "${RECOMP_DIR}/ppc_recomp_shared.h")
    message(FATAL_ERROR "No generated code in ${RECOMP_DIR}. Run XenonRecomp first, or set -DRECOMP_DIR=...")
endif()
if(NOT EXISTS "${XENONRECOMP_DIR}/thirdparty/simde/x86/avx.h")
    message(FATAL_ERROR "simde not found under ${XENONRECOMP_DIR}/thirdparty. Set -DXENONRECOMP_DIR=...")
endif()

# ---------------------------------------------------------------------------
# Generated code
# ---------------------------------------------------------------------------
if(VR_SETUP_LIBS)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/no_guest_code.cpp" "")
    set(RECOMP_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/no_guest_code.cpp")
else()
    file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS "${RECOMP_DIR}/ppc_recomp.*.cpp")
    list(APPEND RECOMP_SOURCES "${RECOMP_DIR}/ppc_func_mapping.cpp")
endif()

add_library(guest_code STATIC ${RECOMP_SOURCES})
target_include_directories(guest_code PUBLIC "${RECOMP_DIR}" "${XENONRECOMP_DIR}/thirdparty/simde")

set(GUEST_CHECKS "${CMAKE_CURRENT_SOURCE_DIR}/src/guest_checks.h")
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl. Don't rely on CMake's default flags (they aren't always
    # applied): exceptions are needed for ExTerminateThread, and the generated
    # code must always be optimized.
    target_compile_options(guest_code PUBLIC "/clang:-march=${VR_ARCH}" /EHsc)
    # /Gw puts each global in its own section so the linker can drop unused
    # ones, like /Gy (part of /O2) does for functions.
    target_compile_options(guest_code PRIVATE /clang:-fno-strict-aliasing -Wno-everything "/FI${GUEST_CHECKS}" /O2 /Gw)
else()
    target_compile_options(guest_code PUBLIC "-march=${VR_ARCH}")
    target_compile_options(guest_code PRIVATE -fno-strict-aliasing -w -include "${GUEST_CHECKS}"
                                              $<$<CONFIG:Debug>:-O2>)
endif()

# ---------------------------------------------------------------------------
# XMA audio decoding: the parts of FFmpeg Xenia uses (Xenia's FFmpeg fork,
# which adds an XMA frame decoder; LGPL). Built from its source in a Xenia
# checkout; without it the game runs silently.
# ---------------------------------------------------------------------------
set(FFMPEG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../xenia/third_party/FFmpeg" CACHE PATH "Xenia's FFmpeg submodule")
if(EXISTS "${FFMPEG_DIR}/libavcodec/wmaprodec.c" AND EXISTS "${FFMPEG_DIR}/config_windows_x86_64.h")
    if(NOT CMAKE_C_COMPILER)
        set(CMAKE_C_COMPILER "${CMAKE_CXX_COMPILER}")
    endif()
    enable_language(C)
    set(FFMPEG_SOURCES
    libavutil/adler32.c libavutil/aes.c libavutil/aes_ctr.c libavutil/audio_fifo.c libavutil/avstring.c
    libavutil/avsscanf.c libavutil/base64.c libavutil/blowfish.c libavutil/bprint.c libavutil/buffer.c
    libavutil/cast5.c libavutil/camellia.c libavutil/channel_layout.c libavutil/color_utils.c libavutil/cpu.c
    libavutil/crc.c libavutil/des.c libavutil/dict.c libavutil/display.c libavutil/dovi_meta.c
    libavutil/downmix_info.c libavutil/encryption_info.c libavutil/error.c libavutil/eval.c libavutil/fifo.c
    libavutil/file.c libavutil/file_open.c libavutil/float_dsp.c libavutil/fixed_dsp.c libavutil/frame.c
    libavutil/hash.c libavutil/hdr_dynamic_metadata.c libavutil/hmac.c libavutil/hwcontext.c
    libavutil/imgutils.c libavutil/integer.c libavutil/intmath.c libavutil/lfg.c libavutil/lls.c
    libavutil/log.c libavutil/log2_tab.c libavutil/mathematics.c libavutil/mastering_display_metadata.c
    libavutil/md5.c libavutil/mem.c libavutil/murmur3.c libavutil/opt.c libavutil/parseutils.c
    libavutil/pixdesc.c libavutil/pixelutils.c libavutil/random_seed.c libavutil/rational.c
    libavutil/reverse.c libavutil/rc4.c libavutil/ripemd.c libavutil/samplefmt.c libavutil/sha.c
    libavutil/sha512.c libavutil/slicethread.c libavutil/spherical.c libavutil/stereo3d.c
    libavutil/threadmessage.c libavutil/time.c libavutil/timecode.c libavutil/tree.c libavutil/twofish.c
    libavutil/utils.c libavutil/xga_font_data.c libavutil/xtea.c libavutil/tea.c libavutil/tx.c
    libavutil/tx_float.c libavutil/tx_double.c libavutil/tx_int32.c libavutil/video_enc_params.c
    libavutil/film_grain_params.c libavutil/x86/cpu.c libavutil/x86/fixed_dsp_init.c
    libavutil/x86/float_dsp_init.c libavutil/x86/imgutils_init.c libavutil/x86/lls_init.c
    libavcodec/ac3_parser.c libavcodec/adts_parser.c libavcodec/allcodecs.c libavcodec/avcodec.c
    libavcodec/avdct.c libavcodec/avpacket.c libavcodec/avpicture.c libavcodec/bitstream.c
    libavcodec/bitstream_filter.c libavcodec/bitstream_filters.c libavcodec/bsf.c libavcodec/codec_desc.c
    libavcodec/codec_par.c libavcodec/d3d11va.c libavcodec/decode.c libavcodec/dirac.c libavcodec/dv_profile.c
    libavcodec/encode.c libavcodec/imgconvert.c libavcodec/jni.c libavcodec/mathtables.c
    libavcodec/mediacodec.c libavcodec/mpeg12framerate.c libavcodec/options.c libavcodec/parser.c
    libavcodec/parsers.c libavcodec/profiles.c libavcodec/qsv_api.c libavcodec/raw.c libavcodec/utils.c
    libavcodec/vorbis_parser.c libavcodec/xiph.c libavcodec/faandct.c libavcodec/faanidct.c
    libavcodec/fdctdsp.c libavcodec/jfdctfst.c libavcodec/jfdctint.c libavcodec/idctdsp.c
    libavcodec/simple_idct.c libavcodec/jrevdct.c libavcodec/mdct_float.c libavcodec/mdct_fixed_32.c
    libavcodec/sinewin.c libavcodec/wma_freqs.c libavcodec/wmaprodec.c libavcodec/wma.c
    libavcodec/wma_common.c libavcodec/null_bsf.c libavcodec/pthread.c libavcodec/pthread_slice.c
    libavcodec/pthread_frame.c libavcodec/avfft.c libavcodec/fft_float.c libavcodec/fft_fixed_32.c
    libavcodec/fft_init_table.c libavcodec/file_open.c libavcodec/x86/constants.c
    libavcodec/x86/fdctdsp_init.c libavcodec/x86/fft_init.c libavcodec/x86/idctdsp_init.c
    libavcodec/x86/fdct.c)
    list(TRANSFORM FFMPEG_SOURCES PREPEND "${FFMPEG_DIR}/")
    add_library(ffmpeg_xma STATIC ${FFMPEG_SOURCES})
    target_include_directories(ffmpeg_xma PUBLIC "${FFMPEG_DIR}")
    target_compile_definitions(ffmpeg_xma PRIVATE HAVE_AV_CONFIG_H _USE_MATH_DEFINES)
    if(WIN32)
        target_include_directories(ffmpeg_xma BEFORE PRIVATE "${FFMPEG_DIR}/compat/atomics/win32")
        if(MINGW)
            # FFmpeg's Windows configuration expects this Visual C++ header; empty will do.
            file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/mingw/crtversion.h" "")
            target_include_directories(ffmpeg_xma PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/mingw")
        endif()
        target_link_libraries(ffmpeg_xma PUBLIC bcrypt)
    else()
        target_include_directories(ffmpeg_xma BEFORE PRIVATE "${FFMPEG_DIR}/compat/atomics/gcc")
    endif()
    # Always optimized: FFmpeg relies on dead-code elimination of disabled features.
    if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" OR MSVC)
        target_compile_options(ffmpeg_xma PRIVATE /O2 /w)
    else()
        target_compile_options(ffmpeg_xma PRIVATE -O2 -w)
    endif()
    set(VR_HAVE_FFMPEG ON)
else()
    message(STATUS "Xenia's FFmpeg not found at '${FFMPEG_DIR}' (set -DFFMPEG_DIR=...); building without game audio")
    set(VR_HAVE_FFMPEG OFF)
endif()

# ---------------------------------------------------------------------------
# Runtime
# ---------------------------------------------------------------------------
file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/d3d12/*.cpp")

if(NOT WIN32)
    file(GLOB LINUX_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/linux/*.cpp")
    list(APPEND RUNTIME_SOURCES ${LINUX_SOURCES})
endif()

# GPU definitions and the shader interpreter, vendored from Xenia (BSD license,
# see third_party/xenia/LICENSE).
set(XENIA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xenia")
set(XENIA_SOURCES
    "${XENIA_DIR}/xenia/gpu/ucode.cc"
    "${XENIA_DIR}/xenia/gpu/xenos.cc"
    "${XENIA_DIR}/xenia/gpu/register_file.cc"
    "${XENIA_DIR}/xenia/gpu/shader_interpreter.cc")

if(VR_SETUP_LIBS)
    add_library(VampireRain STATIC ${RUNTIME_SOURCES} ${XENIA_SOURCES})
    set_target_properties(VampireRain PROPERTIES OUTPUT_NAME vr_runtime)
else()
    add_executable(VampireRain ${RUNTIME_SOURCES} ${XENIA_SOURCES})
endif()
target_include_directories(VampireRain PRIVATE "${XENIA_DIR}")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/updater.cpp" PROPERTIES COMPILE_DEFINITIONS "VR_VERSION=\"${VR_VERSION}\"")
target_link_libraries(VampireRain PRIVATE guest_code)
if(VR_HAVE_FFMPEG)
    target_link_libraries(VampireRain PRIVATE ffmpeg_xma)
    target_compile_definitions(VampireRain PRIVATE VR_HAVE_FFMPEG)
endif()

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(VampireRain PRIVATE /EHsc $<$<NOT:$<CONFIG:Debug>>:/O2 /Gw>)
    # Drop unreferenced code and data and merge identical functions. These
    # are the linker's defaults without /DEBUG; spelled out so a build with
    # debug info (RelWithDebInfo) stays as small.
    target_link_options(VampireRain PRIVATE $<$<NOT:$<CONFIG:Debug>>:/OPT:REF /OPT:ICF>)
endif()

# ---------------------------------------------------------------------------
# In-game menu (Dear ImGui, MIT license), drawn by the D3D12 renderer. Without
# it the Esc menu falls back to the Windows dialogs.
# ---------------------------------------------------------------------------
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../deps/imgui" CACHE PATH "Dear ImGui source folder")
option(VR_OVERLAY "Draw the Esc menu inside the game (needs Dear ImGui)" ON)
if(WIN32 AND VR_OVERLAY AND EXISTS "${IMGUI_DIR}/imgui.cpp" AND EXISTS "${IMGUI_DIR}/backends/imgui_impl_dx12.cpp")
    add_library(imgui STATIC
        "${IMGUI_DIR}/imgui.cpp" "${IMGUI_DIR}/imgui_draw.cpp" "${IMGUI_DIR}/imgui_tables.cpp"
        "${IMGUI_DIR}/imgui_widgets.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_win32.cpp" "${IMGUI_DIR}/backends/imgui_impl_dx12.cpp")
    target_include_directories(imgui PUBLIC "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
    # No demo window, no imgui.ini next to the game, and the DX12 backend
    # compiles its two tiny shaders with d3dcompiler.
    target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS
                                      # the menu reads the controller itself (overlay.cpp FeedGamepad)
                                      IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(imgui PRIVATE /EHsc /O2 /Gw -Wno-everything)
    endif()
    target_link_libraries(imgui PUBLIC d3d12 dxgi d3dcompiler dwmapi)
    target_link_libraries(VampireRain PRIVATE imgui)
    target_compile_definitions(VampireRain PRIVATE VR_HAVE_IMGUI)
    message(STATUS "In-game menu: Dear ImGui from ${IMGUI_DIR}")
elseif(WIN32)
    message(STATUS "In-game menu off (VR_OVERLAY=${VR_OVERLAY}, Dear ImGui at '${IMGUI_DIR}'); Esc opens the Windows dialogs")
endif()

if(WIN32)
    target_compile_definitions(VampireRain PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(MINGW)
        # MinGW's headers declare only what Windows 7 has unless told otherwise
        # (Visual C++'s declare everything). The display scaling calls are newer.
        target_compile_definitions(VampireRain PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    endif()
    target_link_libraries(VampireRain PRIVATE xinput9_1_0 user32 gdi32 d3d12 dxgi xaudio2 ole32 oleaut32 ws2_32 winmm windowscodecs synchronization winhttp bcrypt shell32)
endif()

if(WIN32 AND NOT VR_SETUP_LIBS)
    # The DXC shader compiler (much faster than the built-in fxc) is loaded
    # from beside the exe; copy it from the Windows SDK if the build prompt
    # knows where that is. Without it the runtime falls back to fxc.
    set(VR_SDK_BIN "$ENV{WindowsSdkVerBinPath}x64")
    if(EXISTS "${VR_SDK_BIN}/dxcompiler.dll" AND EXISTS "${VR_SDK_BIN}/dxil.dll")
        add_custom_command(TARGET VampireRain POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VR_SDK_BIN}/dxcompiler.dll" "${VR_SDK_BIN}/dxil.dll" "$<TARGET_FILE_DIR:VampireRain>")
    else()
        message(STATUS "dxcompiler.dll/dxil.dll not found in '${VR_SDK_BIN}'; shaders will compile with fxc")
    endif()
    # Program icon: the game's own, which build.ps1 saves from your copy of
    # the executable (vr_tool icon) - it isn't part of this repository.
    get_filename_component(VR_ICON "${CMAKE_CURRENT_SOURCE_DIR}/../work/icon.ico" ABSOLUTE)
    if(EXISTS "${VR_ICON}")
        include(CheckLanguage)
        check_language(RC)
        if(CMAKE_RC_COMPILER)
            enable_language(RC)
            file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/icon.rc" "1 ICON \"${VR_ICON}\"\n")
            target_sources(VampireRain PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/icon.rc")
            set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/icon.rc" PROPERTIES OBJECT_DEPENDS "${VR_ICON}")
        endif()
    endif()
    # A normal Windows program: no console window (start with --console to
    # get one), still entering at main().
    set_target_properties(VampireRain PROPERTIES WIN32_EXECUTABLE ON)
    # UTF-8 file names, so any folder works (merged into the program's manifest).
    target_sources(VampireRain PRIVATE utf8.manifest)
    target_link_options(VampireRain PRIVATE /ENTRY:mainCRTStartup)
    # Put the game (and the shader compiler DLLs) next to the game files, so
    # it starts with a double-click on VampireRain.exe in the project folder.
    option(VR_COPY_TO_ROOT "Copy VampireRain.exe to the project folder after building" ON)
    if(VR_COPY_TO_ROOT)
        set(VR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_custom_command(TARGET VampireRain POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:VampireRain>" "${VR_ROOT}")
        if(EXISTS "${VR_SDK_BIN}/dxcompiler.dll" AND EXISTS "${VR_SDK_BIN}/dxil.dll")
            add_custom_command(TARGET VampireRain POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VR_SDK_BIN}/dxcompiler.dll" "${VR_SDK_BIN}/dxil.dll" "${VR_ROOT}")
        endif()
    endif()
elseif(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(VampireRain PRIVATE Threads::Threads)
    # Window, keyboard, mouse, controllers and sound.
    find_package(SDL3 CONFIG)
    if(SDL3_FOUND)
        target_link_libraries(VampireRain PRIVATE SDL3::SDL3)
        target_compile_definitions(VampireRain PRIVATE VR_HAVE_SDL)
    else()
        message(WARNING "SDL3 not found (Fedora: SDL3-devel); building without a window, controls and sound")
    endif()
    # The Direct3D 12 renderer, on vkd3d-proton (built as native Linux
    # libraries) and Microsoft's Linux build of DXC. Only their headers are
    # needed here; the game loads the libraries from its own folder, or lib/ in it.
    set(VKD3D_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../deps/vkd3d-proton" CACHE PATH "vkd3d-proton source folder, with its native build in build/")
    set(DXC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../deps/dxc-linux" CACHE PATH "Microsoft's Linux release of DXC, unpacked")
    find_path(VULKAN_HEADERS vulkan/vulkan.h)
    if(SDL3_FOUND AND VULKAN_HEADERS AND EXISTS "${VKD3D_DIR}/build/include/vkd3d_d3d12.h" AND EXISTS "${DXC_DIR}/include/dxc/dxcapi.h")
        target_include_directories(VampireRain SYSTEM PRIVATE "${VKD3D_DIR}/include" "${VKD3D_DIR}/build/include" "${DXC_DIR}/include" "${VULKAN_HEADERS}")
        target_compile_definitions(VampireRain PRIVATE VR_HAVE_VKD3D NOMINMAX)
        target_link_libraries(VampireRain PRIVATE ${CMAKE_DL_LIBS})
        message(STATUS "Direct3D 12 renderer: vkd3d-proton from ${VKD3D_DIR}")
        if(VR_OVERLAY AND EXISTS "${IMGUI_DIR}/imgui.cpp" AND EXISTS "${IMGUI_DIR}/backends/imgui_impl_dx12.cpp")
            # Its Direct3D 12 backend is built by src/linux/imgui_dx12.cpp.
            add_library(imgui STATIC "${IMGUI_DIR}/imgui.cpp" "${IMGUI_DIR}/imgui_draw.cpp" "${IMGUI_DIR}/imgui_tables.cpp" "${IMGUI_DIR}/imgui_widgets.cpp")
            target_include_directories(imgui SYSTEM PUBLIC "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
            target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
            target_link_libraries(VampireRain PRIVATE imgui)
            target_compile_definitions(VampireRain PRIVATE VR_HAVE_IMGUI)
            set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/linux/imgui_dx12.cpp" PROPERTIES
                COMPILE_OPTIONS "-w")
            target_include_directories(VampireRain SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/linux/imgui_win")
        endif()
    else()
        message(WARNING "vkd3d-proton (${VKD3D_DIR}), DXC (${DXC_DIR}) or the Vulkan headers not found; building with the software renderer only")
    endif()
endif()

# ---------------------------------------------------------------------------
# Internet play relay (tools/relay): passes packets between players so nobody
# has to open a port on their own router. Needs no game files.
# ---------------------------------------------------------------------------
add_executable(VampireRainRelay "${CMAKE_CURRENT_SOURCE_DIR}/src/net_tunnel.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/tools/relay/relay.cpp")
target_include_directories(VampireRainRelay PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
    target_link_libraries(VampireRainRelay PRIVATE ws2_32 ole32 oleaut32)
else()
    target_link_libraries(VampireRainRelay PRIVATE Threads::Threads)
endif()
