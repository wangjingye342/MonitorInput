#!/usr/bin/env bash
# 编译 Windows 版（MinGW-w64）
# 与 build.bat 等价，供 CI / MSYS2 使用
set -euo pipefail
cd "$(dirname "$0")"

echo "==> 编译图标资源"
windres app.rc -O coff -o app.res

echo "==> 编译 C 源码"
gcc -O2 -c tray.c -o tray.o

echo "==> 编译 C++ 源码"
g++ -O2 -c popup.cpp -o popup.o

echo "==> 链接"
g++ -O2 -s -mwindows -o MonitorInput.exe tray.o popup.o app.res \
    -luser32 -lshell32 -lgdi32 -ladvapi32 -lgdiplus

rm -f tray.o popup.o app.res
echo "==> 完成: MonitorInput.exe"
