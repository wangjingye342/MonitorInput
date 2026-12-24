@echo off
chcp 65001 >nul
cd /d "%~dp0"

echo [1/3] 编译图标资源...
windres app.rc -O coff -o app.res
if errorlevel 1 goto fail

echo [2/3] 编译 C / C++ 源码...
gcc -O2 -c ../shared/monocypher/monocypher.c -o monocypher.o
if errorlevel 1 goto fail
gcc -O2 -c ../shared/pair.c -o pair.o
if errorlevel 1 goto fail
gcc -O2 -c ../shared/wire.c -o wire.o
if errorlevel 1 goto fail
gcc -O2 -c ../shared/clipboard.c -o clipboard.o
if errorlevel 1 goto fail
gcc -O2 -c tray.c      -o tray.o
if errorlevel 1 goto fail
gcc -O2 -c hdr.c -o hdr.o
if errorlevel 1 goto fail
gcc -O2 -c display.c   -o display.o
if errorlevel 1 goto fail
gcc -O2 -c link.c      -o link.o
if errorlevel 1 goto fail
gcc -O2 -c renamebox.c -o renamebox.o
gcc -O2 -c update.c    -o update.o
if errorlevel 1 goto fail
g++ -O2 -c cliphud.cpp -o cliphud.o
if errorlevel 1 goto fail
g++ -O2 -c imageclip.cpp -o imageclip.o
if errorlevel 1 goto fail
g++ -O2 -c popup.cpp -o popup.o
if errorlevel 1 goto fail
g++ -O2 -c settings.cpp -o settings.o
if errorlevel 1 goto fail

echo [3/3] 链接...
g++ -static -O2 -s -mwindows -o MonitorInput.exe ^
    monocypher.o pair.o wire.o clipboard.o imageclip.o cliphud.o tray.o popup.o settings.o renamebox.o hdr.o display.o link.o update.o app.res ^
    -luser32 -lshell32 -lgdi32 -ladvapi32 -lgdiplus -lws2_32 -liphlpapi -luxtheme -lwinhttp -lbcrypt -lwindowscodecs -lole32 -luuid
if errorlevel 1 goto fail

del /q monocypher.o pair.o wire.o clipboard.o imageclip.o cliphud.o tray.o popup.o settings.o renamebox.o hdr.o display.o link.o update.o app.res 2>nul
echo.
echo 编译完成: MonitorInput.exe
pause
exit /b 0

:fail
echo.
echo 编译失败。请确认已安装 MinGW-w64 (gcc / g++ / windres) 并加入 PATH。
pause
exit /b 1
