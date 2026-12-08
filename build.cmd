@echo off
rem Builds src\ccs_perf.c into build\ccs_perf.dll (MSVC x64, static CRT) and copies it into the mod folder.
setlocal
set VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" set VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /O2 /W4 /WX /MT /LD /Fobuild\ /Febuild\ccs_perf.dll src\ccs_perf.c /link /NOLOGO kernel32.lib || exit /b 1
cl /nologo /O2 /W4 /WX /MT /LD /Fobuild\ /Febuild\roll_plan.dll src\roll_plan.c /link /NOLOGO kernel32.lib || exit /b 1
copy /y build\ccs_perf.dll mod\CCSPerfFix\ccs_perf.dll >nul || exit /b 1
if not exist mod\CCSPerfFix\RestorePlan mkdir mod\CCSPerfFix\RestorePlan
copy /y build\roll_plan.dll mod\CCSPerfFix\RestorePlan\roll_plan.dll >nul || exit /b 1
echo built mod\CCSPerfFix\ccs_perf.dll
