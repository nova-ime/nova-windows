@echo off
setlocal
rem x64 Native Tools prompt, matching x64 Release libraries and Boost headers.
set "root=%~dp0..\.."
set "dll=%~f1"
set "theme=%~f2"
set "libs=%~f3"
set "ui=%~f4"
set "out=%~f5"
if not defined libs set "libs=%root%\msbuild\Release\x64"
if not defined ui set "ui=%root%\nova-ui\include"
if not defined out set "out=%root%\.verify\panel-mask"
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" goto usage
if not exist "%dll%" goto usage
if not exist "%theme%\skin.yaml" goto usage
if not exist "%libs%\WeaselUI.lib" goto usage
if not exist "%libs%\WeaselIPC.lib" goto usage
if not exist "%ui%\nova_ui.h" goto usage
if not exist "%BOOST_ROOT%\boost" goto usage
if not exist "%out%" mkdir "%out%"
pushd "%out%" || exit /b 1
cl.exe /nologo /O2 /MT /MP /EHsc /utf-8 /std:c++17 /DUNICODE /D_UNICODE /DNDEBUG ^
 /I"%~dp0." /I"%root%\include" /I"%ui%" /I"%BOOST_ROOT%" /I"%root%\nova\win-setup\inc" ^
 "%~dp0PanelMaskTest.cpp" "%root%\WeaselUI\WeaselUI.cpp" "%root%\WeaselUI\WeaselPanel.cpp" "%root%\WeaselUI\NovaRenderer.cpp" ^
 /Fe:PanelMaskTest.exe /link /LTCG "%libs%\WeaselUI.lib" "%libs%\WeaselIPC.lib" ^
 user32.lib gdi32.lib imm32.lib advapi32.lib usp10.lib dwmapi.lib ole32.lib oleaut32.lib ^
 uuid.lib shell32.lib dcomp.lib d2d1.lib dwrite.lib windowscodecs.lib d3d11.lib dxgi.lib shlwapi.lib || goto failed
PanelMaskTest.exe "%dll%" "%theme%" || goto failed
popd
exit /b 0
:failed
popd
exit /b 1
:usage
echo Set BOOST_ROOT and run panel-mask.cmd renderer.dll static-theme-dir [lib-dir] [nova-ui-include] [build-dir] in x64 Native Tools.
exit /b 1
