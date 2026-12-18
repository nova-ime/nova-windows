@echo off
setlocal
rem Usage from an x64 Native Tools prompt:
rem skin-host.cmd renderer.dll grid-lamp-root [unpacked-export] [nova-ui-include] [nova-ui-src-or-lib] [build-dir]
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" (
  echo Use the x64 Native Tools Command Prompt for Visual Studio.
  exit /b 1
)
set "root=%~dp0..\.."
set "dll=%~f1"
set "fixture=%~f2"
set "exported=%~f3"
set "include_ui=%~f4"
set "ui=%~f5"
set "out=%~f6"
if not defined include_ui set "include_ui=%root%\nova-ui\include"
if not defined ui set "ui=%root%\nova-ui\src"
if not defined out set "out=%root%\.verify\static-host"
if not exist "%dll%" goto usage
if not exist "%fixture%\grid-lamp-base\theme.yaml" goto usage
if not exist "%fixture%\grid-lamp-static\skin.yaml" goto usage
if not exist "%include_ui%\nova_ui.h" goto usage
if defined exported if not exist "%exported%\skin.yaml" goto usage
set "sources="
if exist "%ui%\layout.cc" (
  set sources="%ui%\layout.cc" "%ui%\model.cc" "%ui%\theme.cc"
) else (
  if exist "%ui%\nova-ui.lib" set sources="%ui%\nova-ui.lib"
  if not exist "%ui%" goto usage
)
if not defined sources set sources="%ui%"
if not exist "%out%" mkdir "%out%"
pushd "%out%" || exit /b 1
set "flags=/nologo /MP /std:c++17 /utf-8 /EHsc /MT /DUNICODE /D_UNICODE /DNOMINMAX"
cl.exe %flags% /I"%include_ui%" /LD "%~dp0Incompatible.cpp" /Fe:Incompatible.dll || goto failed
cl.exe %flags% /I"%~dp0." /I"%root%\include" /I"%include_ui%" "%~dp0SkinHostTest.cpp" "%root%\WeaselUI\NovaRenderer.cpp" %sources% /Fe:SkinHostTest.exe /link d2d1.lib dwrite.lib windowscodecs.lib ole32.lib user32.lib || goto failed
SkinHostTest.exe "%dll%" "%fixture%" "%exported%" || goto failed
cl.exe %flags% /I"%include_ui%" "%~dp0ThemeCacheTest.cpp" %sources% /Fe:ThemeCacheTest.exe /link advapi32.lib || goto failed
ThemeCacheTest.exe "%fixture%" || goto failed
popd
exit /b 0
:failed
popd
exit /b 1
:usage
echo Expected renderer DLL, grid-lamp directory, optional extracted static plugin, nova-ui include, source directory or .lib, and build directory.
exit /b 1
