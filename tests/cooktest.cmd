@echo off
rem Builds tests\cooktest.c (the bridge's shape cache on the real PhysX cooking DLL) and runs it in
rem tests\cook-run\. Needs an NVIDIA GPU and the PhysX System Software. Exit code 0 = pass.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
if not exist cook-run mkdir cook-run
cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /W3 /MT cooktest.c /Focook-run\ /link /OUT:cook-run\cooktest.exe kernel32.lib user32.lib crypt32.lib >cook-run\build.log 2>&1 || (type cook-run\build.log & exit /b 1)
set "RRB_COOKING284=none"
"%~dp0cook-run\cooktest.exe" "%~dp0cook-run"
