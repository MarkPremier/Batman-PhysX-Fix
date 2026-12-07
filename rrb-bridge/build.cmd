@echo off
rem Builds the replacement RRB.dll (GRB_1 backend) and the rrbdrive test driver, 32-bit.
setlocal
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
if not exist out mkdir out
cl /nologo /D_CRT_SECURE_NO_WARNINGS /O2 /Zi /W3 /MT /LD rrb_bridge.c /Foout\ /Fdout\ /link /DEF:RRB.def /OUT:out\RRB.dll /PDB:out\RRB.pdb kernel32.lib user32.lib crypt32.lib || exit /b 1
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /Zi /W3 /MT rrbdrive.c /Foout\ /Fdout\drive.pdb /link /OUT:out\rrbdrive.exe kernel32.lib user32.lib || exit /b 1
echo Built %~dp0out\RRB.dll and out\rrbdrive.exe
