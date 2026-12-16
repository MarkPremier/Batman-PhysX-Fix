@echo off
rem Builds tests\clothtest.c and runs it against ..\PhysXLoader.dll (the built proxy) in
rem tests\cloth-run\ as ShippingPC-BmGame.exe, with ClothDampingFix on (also when the key is
rem missing) and off. Exit code 0 = pass.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
echo %INCLUDE% | find /i "\ucrt" >nul || set "INCLUDE=%INCLUDE%;%WindowsSdkDir%include\%WindowsSDKVersion%ucrt"
echo %LIB% | find /i "\ucrt" >nul || set "LIB=%LIB%;%WindowsSdkDir%lib\%WindowsSDKVersion%ucrt\x86"
if not exist cloth-run mkdir cloth-run
cl /nologo /D_CRT_SECURE_NO_WARNINGS /Od /W3 /MT clothtest.c /Focloth-run\ /link /OUT:cloth-run\ShippingPC-BmGame.exe kernel32.lib user32.lib >cloth-run\build.log 2>&1 || (type cloth-run\build.log & exit /b 1)
copy /y ..\PhysXLoader.dll cloth-run\ >nul
cd cloth-run
del /q ArkhamPhysXFix.log ArkhamPhysXFix.ini 2>nul
"%CD%\ShippingPC-BmGame.exe" fix || exit /b 1
>ArkhamPhysXFix.ini echo [PhysX]
>>ArkhamPhysXFix.ini echo ClothDampingFix=0
"%CD%\ShippingPC-BmGame.exe" nofix || exit /b 1
copy /y ..\..\ArkhamPhysXFix.ini . >nul
"%CD%\ShippingPC-BmGame.exe" fix || exit /b 1
findstr /c:"cloth damping" ArkhamPhysXFix.log
exit /b 0
