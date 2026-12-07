@echo off
rem Builds tests\fftest.c (rrb-bridge\forcefield.h against PhysX 2.8.1's own force fields) and
rem runs it in tests\ff-run\ with the built proxy PhysXLoader.dll. Exit code 0 = pass.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
if not exist ff-run mkdir ff-run
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /W3 /MT fftest.c /Foff-run\ /link /OUT:ff-run\fftest.exe kernel32.lib user32.lib >ff-run\build.log 2>&1 || (type ff-run\build.log & exit /b 1)
copy /y ..\PhysXLoader.dll ff-run\ >nul
cd ff-run
"%~dp0ff-run\fftest.exe"
exit /b %errorlevel%
