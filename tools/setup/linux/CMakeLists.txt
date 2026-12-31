cmake_minimum_required(VERSION 3.20)
project(VampireRainSetupLinux LANGUAGES CXX)

# The setup program for Linux; see make_setup.sh, which builds and packs it.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(VR_VERSION "" CACHE STRING "Release version, set by make_setup.sh")
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../deps/imgui" CACHE PATH "Dear ImGui source folder")

find_package(SDL3 REQUIRED CONFIG)
find_package(Threads REQUIRED)
add_executable(VampireRainSetup setup.cpp
    "${IMGUI_DIR}/imgui.cpp" "${IMGUI_DIR}/imgui_draw.cpp" "${IMGUI_DIR}/imgui_tables.cpp" "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp" "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
target_include_directories(VampireRainSetup PRIVATE "${IMGUI_DIR}" "${IMGUI_DIR}/backends" "${IMGUI_DIR}/misc/cpp")
target_compile_definitions(VampireRainSetup PRIVATE "VR_VERSION=\"${VR_VERSION}\"" IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS)
target_link_libraries(VampireRainSetup PRIVATE SDL3::SDL3 Threads::Threads ${CMAKE_DL_LIBS})
set_target_properties(VampireRainSetup PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN/setup_files/lib")
