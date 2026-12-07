@echo off
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /W3 /I "P:\SteamLibrary\steamapps\common\Batman Arkham Asylum GOTY\ArkhamPhysXFix" qltest.c /link /SAFESEH:NO kernel32.lib >build.log 2>&1 || (type build.log & exit /b 1)
type build.log
echo built
