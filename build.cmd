@echo off
rem SPDX-License-Identifier: Apache-2.0
rem Copyright 2026 The Tonewire authors

rem Builds the app, the driver and the test tools into build\ (or the folder named in OUT)
setlocal
cd /d "%~dp0"
where cl >nul 2>&1 && goto found
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
for /f "tokens=*" %%i in ('vswhere -latest -products * -property installationPath') do set VS=%%i
if "%VS%"=="" echo Visual Studio 2022 or its Build Tools with C++ are missing. & exit /b 1
call "%VS%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -no_logo
:found
if "%OUT%"=="" set OUT=build
set OUT=%OUT:/=\%
if not exist %OUT%\obj mkdir %OUT%\obj
if not exist %OUT%\objd mkdir %OUT%\objd
if not exist %OUT%\objt mkdir %OUT%\objt
set W=/nologo /O2 /MT /MP /W4 /wd4100 /wd4127 /utf-8 /DNOMINMAX /DUNICODE /D_UNICODE /Ithird_party\cwASIO
set BUILD=local
for /f %%i in ('git rev-parse --short HEAD 2^>nul') do set BUILD=%%i
set ENGINE=core\settings.cpp core\glide.cpp net\adapter.cpp net\ptp.cpp net\gate.cpp net\sap.cpp net\follow.cpp net\receiver.cpp net\sender.cpp net\watcher.cpp net\engine.cpp
cl %W% /DNDEBUG /c /TC /wd4028 /wd4996 /wd4245 /wd4267 /wd4018 third_party\cwASIO\cwASIO.c third_party\cwASIO\cwASIOdriver.c /Fo%OUT%\objd\ || exit /b 1
rc /nologo /fo%OUT%\objd\driver.res driver\driver.rc || exit /b 1
cl %W% /std:c++17 /EHsc /LD driver\driver.cpp %OUT%\objd\driver.res %OUT%\objd\cwASIO.obj %OUT%\objd\cwASIOdriver.obj /Fo%OUT%\objd\ /Fe%OUT%\Tonewire_asio.dll /link /DEF:third_party\cwASIO\cwASIOdriver.def || exit /b 1
cl %W% /std:c++17 /EHsc tests\console.cpp app\windows.cpp app\usbcard.cpp %ENGINE% /Fo%OUT%\obj\ /Fe%OUT%\tonewire_console.exe || exit /b 1
rc /nologo /fo%OUT%\obj\app.res app\app.rc || exit /b 1
cl %W% /DTONEWIRE_BUILD=\"%BUILD%\" /std:c++17 /EHsc app\app.cpp app\ui.cpp app\draw.cpp app\german.cpp app\listen.cpp app\windows.cpp app\usbcard.cpp %ENGINE% %OUT%\obj\app.res /Fo%OUT%\obj\ /Fe%OUT%\Tonewire.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
set T=/nologo /std:c++17 /O2 /MT /MP /EHsc /W3 /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /Ithird_party\cwASIO /Fo%OUT%\objt\
cl %T% tests\source.cpp /Fe%OUT%\source.exe || exit /b 1
cl %T% tests\player.cpp /Fe%OUT%\player.exe || exit /b 1
cl %T% tests\plug.cpp /Fe%OUT%\plug.exe || exit /b 1
cl %T% tests\host.cpp /Fe%OUT%\host.exe || exit /b 1
cl %T% tests\multihost.cpp /Fe%OUT%\multihost.exe || exit /b 1
cl %W% /std:c++17 /EHsc tests\unit.cpp app\listen.cpp app\german.cpp app\windows.cpp app\usbcard.cpp %ENGINE% /Fo%OUT%\objt\ /Fe%OUT%\unit.exe || exit /b 1
echo BUILT
