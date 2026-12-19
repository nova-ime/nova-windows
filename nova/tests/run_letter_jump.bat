@echo off
setlocal
pushd "%~dp0..\.." || exit /b 1
if not exist build\letter-jump mkdir build\letter-jump
cl /nologo /utf-8 /std:c++17 /EHsc /W4 /Iinclude /IWeaselTSF nova/tests/alt_key_event_test.cpp user32.lib /Fo:build/letter-jump/alt.obj /Fe:build/letter-jump/alt-test.exe
if errorlevel 1 (popd & exit /b 1)
build\letter-jump\alt-test.exe
set "TEST_RESULT=%errorlevel%"
popd
exit /b %TEST_RESULT%
