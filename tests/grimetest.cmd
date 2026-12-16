@echo off
rem Builds tests\grimetest.c and runs the game's own object set-up and sort code (read from
rem ..\..\Binaries\ShippingPC-BmGame.exe, or the path given) with and without grime_order.h.
rem Exit code 0 = pass.
setlocal
cd /d "%~dp0"
set "GAME=%~1"
if "%GAME%"=="" set "GAME=..\..\Binaries\ShippingPC-BmGame.exe"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
if not exist grime-run mkdir grime-run
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /W3 /MT grimetest.c /Fogrime-run\ /link /OUT:grime-run\grimetest.exe /BASE:0x10000000 /DYNAMICBASE:NO /FIXED /SAFESEH:NO kernel32.lib user32.lib >grime-run\build.log 2>&1 || (type grime-run\build.log & exit /b 1)
grime-run\grimetest.exe "%GAME%"
