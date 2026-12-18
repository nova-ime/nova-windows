@echo off
setlocal
rem From the x64 Native Tools prompt. Optional output and nova-ui directories.
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" exit /b 1
set "out=%~dp0..\output"
set "ui=%~dp0..\nova-ui"
if not "%~1"=="" set "out=%~f1"
if not "%~2"=="" set "ui=%~f2"
if not exist "%ui%\src\skin_plan.cc" exit /b 1
if not exist "%out%" mkdir "%out%"
if not exist "%out%\obj\skin" mkdir "%out%\obj\skin"
pushd "%out%\obj\skin" || exit /b 1
cl.exe /nologo /std:c++17 /utf-8 /W4 /EHsc /permissive- /MT /O2 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE ^
  /I"%~dp0..\include" /I"%ui%\include" /LD "%~dp0Renderer.cpp" "%ui%\src\skin_plan.cc" ^
  /Fe:"%out%\NovaSkinRenderer.dll" /link /IMPLIB:NovaSkinRenderer.lib /MACHINE:X64 /OPT:REF /OPT:ICF
set "status=%errorlevel%"
popd
exit /b %status%
