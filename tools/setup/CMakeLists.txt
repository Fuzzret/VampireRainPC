cmake_minimum_required(VERSION 3.20)
project(VampireRainSetup LANGUAGES CXX RC)

# The setup program for players (see setup.cpp). Built by make_setup.ps1 with
# llvm-mingw, so that it runs without any Visual C++ runtime installed.
if(NOT MINGW)
    message(FATAL_ERROR "Build this with llvm-mingw (use make_setup.ps1)")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(VR_VERSION "dev" CACHE STRING "Version shown in setup.log")

add_executable(VampireRainSetup WIN32 setup.cpp "${CMAKE_CURRENT_BINARY_DIR}/setup.rc")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/setup.rc" "1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/setup.manifest\"\n")
target_compile_definitions(VampireRainSetup PRIVATE "VR_VERSION=\"${VR_VERSION}\"" _WIN32_WINNT=0x0A00)
target_compile_options(VampireRainSetup PRIVATE -municode -Wall)
target_link_options(VampireRainSetup PRIVATE -municode -static -s)
target_link_libraries(VampireRainSetup PRIVATE comctl32 ole32 shell32 uuid)
