@echo off
rem Package Nova-<VERSION>-installer.exe on Windows using NSIS (makensis.exe).
rem Invoked by nova/package.sh over SSH so Windows-only filesystem/installer issues
rem (reserved names, path limits, extraction failures) are caught before returning the exe.
rem Keep this file ASCII-only: cmd parses .bat in the console code page.
setlocal EnableExtensions
if not defined NOVA_ROOT set "NOVA_ROOT=C:\nova"
set "R=%NOVA_ROOT%"
set "W=%R%\nova-windows"
set "OUT=%W%\output"

set "VERSION=%~1"
if not defined VERSION set "VERSION=%NOVA_VERSION%"
if not defined VERSION set "VERSION=1.0.5"

set "VI_VERSION=%~2"
if not defined VI_VERSION set "VI_VERSION=%NOVA_VI_VERSION%"
if not defined VI_VERSION set "VI_VERSION=%VERSION%.0"

call :find_nsis || goto fail

echo [pack] == check binaries and data
for %%f in (weasel.dll weaselx64.dll NovaServer.exe WeaselDeployer.exe NovaPlugins.exe WeaselSetup.exe WeaselLanguageProfile.ps1 start_service.bat stop_service.bat rime.dll rime_deployer.exe LICENSE.txt nova.nsi) do (
  if not exist "%OUT%\%%f" (
    echo [pack] missing %OUT%\%%f
    goto fail
  )
)
for %%f in (zrm\keys.tsv flypy\keys.tsv mspy\keys.tsv sogou\keys.tsv aux-zrm\codes.tsv aux-flypy\codes.tsv aux-moqi\codes.tsv) do (
  if not exist "%OUT%\nova-data\plugins\%%f" (
    echo [pack] missing %OUT%\nova-data\plugins\%%f
    goto fail
  )
)

if not exist "%OUT%\archives" mkdir "%OUT%\archives"
set "EXE=%OUT%\archives\Nova-%VERSION%-installer.exe"
if exist "%EXE%" del /f /q "%EXE%"

echo [pack] == makensis %VERSION% (%VI_VERSION%)
pushd "%OUT%" || goto fail
"%MAKENSIS%" /V2 "/DNOVA_VERSION=%VERSION%" "/DNOVA_VI_VERSION=%VI_VERSION%" nova.nsi > "%R%\pack-nsis.log" 2>&1
set "NSIS_RC=%ERRORLEVEL%"
popd
if not "%NSIS_RC%"=="0" (
  type "%R%\pack-nsis.log"
  echo [pack] makensis failed with code %NSIS_RC%
  goto fail
)
if not exist "%EXE%" (
  echo [pack] missing output installer %EXE%
  goto fail
)

set "DESKTOP=%USERPROFILE%\Desktop"
for /f "usebackq delims=" %%d in (`powershell -NoProfile -Command "[Environment]::GetFolderPath('Desktop')" 2^>nul`) do (
  if exist "%%d" set "DESKTOP=%%d"
)
if exist "%DESKTOP%" (
  taskkill /f /im "Nova-%VERSION%-installer.exe" >nul 2>&1
  ping -n 2 127.0.0.1 >nul
  copy /y "%EXE%" "%DESKTOP%\Nova-%VERSION%-installer.exe" >nul
  if errorlevel 1 (
    echo [pack] warning: Desktop installer is locked, skipped Desktop copy
  ) else (
    echo [pack] desktop %DESKTOP%\Nova-%VERSION%-installer.exe
  )
)

if "%NOVA_WIN_INSTALL_TEST%"=="1" (
  echo [pack] == silent install smoke test
  "%EXE%" /S
  if errorlevel 1 (
    echo [pack] silent install failed
    goto fail
  )
  set "INST=%ProgramFiles%\Nova\nova-%VERSION%"
  for %%f in (NovaServer.exe NovaPlugins.exe WeaselDeployer.exe rime.dll data\plugins\aux-zrm\codes.tsv data\plugins\aux-flypy\codes.tsv data\plugins\aux-moqi\codes.tsv) do (
    if not exist "%ProgramFiles%\Nova\nova-%VERSION%\%%f" (
      echo [pack] install smoke test missing: %ProgramFiles%\Nova\nova-%VERSION%\%%f
      goto fail
    )
  )
  echo [pack] INSTALL_TEST_OK
)

for /f "skip=1 tokens=1" %%h in ('certutil -hashfile "%EXE%" SHA256') do (
  if not defined PACK_SHA set "PACK_SHA=%%h"
)
echo [pack] SHA256 %PACK_SHA%
echo [pack] PACK_OK
exit /b 0

:fail
echo [pack] PACK_FAILED
exit /b 1

:find_nsis
if defined NOVA_NSIS if exist "%NOVA_NSIS%" (set "MAKENSIS=%NOVA_NSIS%" & exit /b 0)
if exist "%R%\tools\nsis\makensis.exe" (set "MAKENSIS=%R%\tools\nsis\makensis.exe" & exit /b 0)
if exist "%ProgramFiles(x86)%\NSIS\makensis.exe" (set "MAKENSIS=%ProgramFiles(x86)%\NSIS\makensis.exe" & exit /b 0)
if exist "%ProgramFiles%\NSIS\makensis.exe" (set "MAKENSIS=%ProgramFiles%\NSIS\makensis.exe" & exit /b 0)
for /f "delims=" %%p in ('where makensis.exe 2^>nul') do (set "MAKENSIS=%%p" & exit /b 0)
echo [pack] makensis.exe not found. Install NSIS on the Windows build machine (e.g. install_nsis.bat or winget install NSIS.NSIS).
exit /b 1
