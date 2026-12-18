@echo off
setlocal
rem Usage from an x64 Native Tools prompt, after the Release build.
set "root=%~dp0..\.."
set "samples=%~f1"
set "renderer=%~f3"
set "out=%~f2"
if not defined out set "out=%root%\.verify\appearance"
if not exist "%samples%\grid-lamp-static.novaplugin" if not exist "%samples%\layered.novaplugin" exit /b 2
if not exist "%samples%\grid-lamp-base.novaplugin" if not exist "%samples%\base.novaplugin" exit /b 2
if not exist "%out%" mkdir "%out%"
pushd "%root%\NovaPlugins" || exit /b 1
rc.exe /nologo /fo "%out%\appearance.res" NovaPlugins.rc || exit /b 1
popd
pushd "%out%" || exit /b 1
cl.exe /nologo /std:c++17 /DNOVA_APP_VERSION=\"1.0.7\" /O1 /Gy /MT /EHsc /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DNDEBUG ^
 /I"%root%\include" /I"%root%\nova-ui\include" /I"%root%\WeaselDeployer" /I"%BOOST_ROOT%" /I"%root%\nova\win-setup\inc" ^
 "%~dp0AppearanceTest.cpp" "%root%\NovaPlugins\NovaMarketplace.cpp" appearance.res ^
 /link /OPT:REF /LTCG /LIBPATH:"%root%\msbuild\Release\x64" /LIBPATH:"%BOOST_ROOT%\stage\lib" WeaselUI.lib WeaselIPC.lib ^
 d2d1.lib dwrite.lib windowscodecs.lib winhttp.lib bcrypt.lib comctl32.lib uxtheme.lib gdi32.lib comdlg32.lib ^
 advapi32.lib shell32.lib ole32.lib oleaut32.lib shlwapi.lib user32.lib uuid.lib /manifest:embed || goto failed
if defined renderer (
  AppearanceTest.exe "%samples%" "%renderer%" || goto failed
) else (
  AppearanceTest.exe "%samples%" || goto failed
)
popd
exit /b 0
:failed
popd
exit /b 1
