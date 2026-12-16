@echo off
rem Builds tests\limittest.c and runs the game's own particle setup code (read from
rem ..\..\Binaries\ShippingPC-BmGame.exe, or the path given) with and without the new limits.
rem Exit code 0 = pass.
setlocal
cd /d "%~dp0"
set "GAME=%~1"
if "%GAME%"=="" set "GAME=..\..\Binaries\ShippingPC-BmGame.exe"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
if not exist limit-run mkdir limit-run
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /W3 /MT limittest.c /Folimit-run\ /link /OUT:limit-run\limittest.exe /BASE:0x10000000 /DYNAMICBASE:NO /FIXED /SAFESEH:NO kernel32.lib user32.lib >limit-run\build.log 2>&1 || (type limit-run\build.log & exit /b 1)
limit-run\limittest.exe "%GAME%"
