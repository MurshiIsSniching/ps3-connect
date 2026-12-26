#!/bin/sh
# Компилира PS3Connect.exe под Linux/WSL. Нужен пакет: g++-mingw-w64-x86-64
set -e
cd "$(dirname "$0")"
OUT=${OUT:-PS3Connect.exe}
RES=$(mktemp)
VIG=$(mktemp)
trap 'rm -f "$RES" "$VIG"' EXIT
x86_64-w64-mingw32-windres -I res res/app.rc -O coff -o "$RES"
x86_64-w64-mingw32-g++-posix -std=c++17 -O2 -w -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -Ithird_party/compat \
  -Ithird_party/ViGEmClient/include -c third_party/ViGEmClient/src/ViGEmClient.cpp -o "$VIG"
x86_64-w64-mingw32-g++-posix -std=c++17 -O2 -s -Wall -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 $EXTRA \
  src/main.cpp "$VIG" "$RES" -o "$OUT" -Ithird_party/ViGEmClient/include -municode -mwindows -static \
  -lgdiplus -lsetupapi -lbthprops -lwinhttp -lwintrust -lcrypt32 -lversion -lole32 -lshell32 -lgdi32 -ladvapi32
