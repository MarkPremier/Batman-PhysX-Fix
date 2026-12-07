@echo off
rem Builds PhysXLoader.dll (32-bit) from physxloader_proxy.c. Output goes next to this script.
setlocal
set "VSDIR="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%%VSWHERE%%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo Visual Studio C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
rem Some vcvars versions leave out the Universal CRT paths: add them if missing.
echo %INCLUDE% | find /i "\ucrt" >nul || if exist "%WindowsSdkDir%include\%WindowsSDKVersion%ucrt" (
    set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
    set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
)
cd /d "%~dp0"
cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /GS- /W3 /LD /MT physxloader_proxy.c /link /DEF:physxloader_proxy.def /OUT:PhysXLoader.dll /SAFESEH:NO kernel32.lib user32.lib version.lib pdh.lib delayimp.lib /DELAYLOAD:pdh.dll || exit /b 1
del /q physxloader_proxy.obj physxloader_proxy.exp physxloader_proxy.lib PhysXLoader.exp PhysXLoader.lib 2>nul
echo Built %~dp0PhysXLoader.dll
