@echo off
rem Builds and runs the offline tests of ccs_perf.c (MSVC x64).
setlocal
set VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" set VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
if not exist ..\build mkdir ..\build
cl /nologo /O2 /W3 /MT /Fo..\build\ /Fe..\build\test_window.exe test_window.c /link /NOLOGO kernel32.lib || exit /b 1
..\build\test_window.exe
if errorlevel 1 exit /b 1
cl /nologo /O2 /W3 /MT /Fo..\build\ /Fe..\build\test_save_scan.exe test_save_scan.c /link /NOLOGO kernel32.lib || exit /b 1
..\build\test_save_scan.exe
if errorlevel 1 exit /b 1
rem the coin roll plan: built here, run on a copy of a save (test_roll_plan.exe <save> <out plan>)
cl /nologo /O2 /W4 /WX /MT /Fo..\build\ /Fe..\build\test_roll_plan.exe test_roll_plan.c /link /NOLOGO kernel32.lib || exit /b 1
echo built ..\build\test_roll_plan.exe
rem the Lua bridge of a UE4SS build: test_ue4ss_lua.exe <UE4SS.dll>
cl /nologo /O2 /W4 /WX /MT /Fo..\build\ /Fe..\build\test_ue4ss_lua.exe test_ue4ss_lua.c /link /NOLOGO kernel32.lib || exit /b 1
echo built ..\build\test_ue4ss_lua.exe
