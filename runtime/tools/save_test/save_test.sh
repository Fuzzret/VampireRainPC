#!/bin/sh
# Builds and runs the save tests: save_test.sh <C++ compiler> <empty folder to work in>
# The code under test only needs LOG from kernel.h, which itself needs the
# recompiled game, so it is built next to a stand-in for it.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$2
mkdir -p "$out"
cp "$here/../../src/save_backup.cpp" "$here/../../src/save_backup.h" "$here/save_test.cpp" "$out/"
cat > "$out/kernel.h" <<'H'
#pragma once
#include <cstdio>
#define LOG(...) (printf("    " __VA_ARGS__), printf("\n"))
H
cd "$out"
"$1" -std=c++20 -O1 -Wall -Wextra save_backup.cpp save_test.cpp -o save_test.exe
./save_test.exe .
