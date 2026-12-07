@echo off
rem Builds tests\debristest.c and runs it against ..\PhysXLoader.dll (the built proxy) in
rem tests\debris-run\ as ShippingPC-BmGame.exe with [Diagnostics] DebrisLog=1, then shows the log.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
if not exist debris-run mkdir debris-run
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /W3 /MT debristest.c /Fodebris-run\ /link /OUT:debris-run\ShippingPC-BmGame.exe kernel32.lib user32.lib >debris-run\build.log 2>&1 || (type debris-run\build.log & exit /b 1)
copy /y ..\PhysXLoader.dll debris-run\ >nul
copy /y ..\ArkhamPhysXFix.ini debris-run\ >nul
del /q debris-run\ArkhamPhysXFix.log 2>nul
cd debris-run
"%~dp0debris-run\ShippingPC-BmGame.exe"
echo exit code %errorlevel%
