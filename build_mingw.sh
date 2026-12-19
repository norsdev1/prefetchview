#!/bin/sh
# Cross-compile from Linux (or MSYS2) with MinGW-w64. Output: build/PrefetchParser.exe (static, no DLLs needed).
set -e
cd "$(dirname "$0")"
mkdir -p build
x86_64-w64-mingw32-windres res/app.rc -O coff -o build/app.res.o
x86_64-w64-mingw32-g++ -std=c++17 -O2 -s -municode -mwindows -static -D_WIN32_WINNT=0x0A00 -Wall \
  src/main.cpp src/prefetch.cpp src/checks.cpp build/app.res.o -o build/PrefetchParser.exe \
  -ld2d1 -ldwrite -lwindowscodecs -lcomctl32 -ldwmapi -lwintrust -lcrypt32 -lshell32 -lole32 -luuid -ladvapi32 -lgdi32
echo "built build/PrefetchParser.exe"
