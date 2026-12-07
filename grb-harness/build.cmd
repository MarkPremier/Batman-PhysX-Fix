@echo off
rem Builds a 32-bit console test from <name>.c in this folder: build.cmd jittest
setlocal
if "%~1"=="" (echo usage: build.cmd ^<name^> & exit /b 1)
set "VSDIR="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%%VSWHERE%%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo Visual Studio C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
echo %INCLUDE% | find /i "\ucrt" >nul || if exist "%WindowsSdkDir%include\%WindowsSDKVersion%ucrt" (
    set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
    set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
)
cd /d "%~dp0"
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /Zi /W3 /MT %~1.c /link /OUT:%~1.exe kernel32.lib user32.lib || exit /b 1
del /q %~1.obj 2>nul
echo Built %~dp0%~1.exe
