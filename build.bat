@echo off
rem Multi-Galois Field Explorer - build script (MSVC, no third-party libraries).
rem   build.bat            core + tests + cli + app + CUDA dll (if nvcc is installed)
rem   build.bat core       core library only
rem   build.bat tests      core + tests        (then: bin\mgfe_tests.exe and bin\mgfe_utests.exe)
rem   build.bat cli        core + cli          (then: bin\mgfe_cli.exe help)
rem   build.bat app        core + app          (then: bin\mgfe.exe)
rem   build.bat cuda       the CUDA backend    (bin\mgfe_cuda.dll)
rem   build.bat debug ...  same with debug flags
setlocal enabledelayedexpansion
cd /d "%~dp0"
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"

if not defined VCINSTALLDIR (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if not exist "!VSWHERE!" ( echo [build] vswhere.exe not found - install Visual Studio with C++ tools & exit /b 1 )
  for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
  if not defined VSINSTALL ( echo [build] no Visual Studio C++ toolset found & exit /b 1 )
  call "!VSINSTALL!\VC\Auxiliary\Build\vcvars64.bat" >nul
)

set "OPT=/O2 /DNDEBUG"
if /i "%1"=="debug" ( set "OPT=/Od /Zi /DDEBUG" & shift )
set "TARGET=%1"
if "%TARGET%"=="" set "TARGET=all"

if not exist bin mkdir bin
if not exist build\core mkdir build\core
if not exist build\tests mkdir build\tests
if not exist build\cli mkdir build\cli
if not exist build\app mkdir build\app

set "CFLAGS=/nologo /std:c11 %OPT% /W4 /utf-8 /MP /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /wd4100 /wd4201 /Isrc\core"
set "CORE_SRC=src\core\gfx_common.c src\core\gf.c src\core\poly.c src\core\mat.c src\core\chain.c src\core\encode.c src\core\extrap.c src\core\dict.c src\core\numerology.c src\core\insight.c src\core\batch.c src\core\gpu_loader.c src\core\threads_win32.c"

if /i "%TARGET%"=="cuda" goto cuda

echo [build] core
cl %CFLAGS% /c %CORE_SRC% /Fo:build\core\ || exit /b 1
lib /nologo /out:build\mgfe_core.lib build\core\*.obj || exit /b 1
if /i "%TARGET%"=="core" goto done

if /i "%TARGET%"=="all" goto tests
if /i "%TARGET%"=="tests" goto tests
if /i "%TARGET%"=="cli" goto cli
if /i "%TARGET%"=="app" goto app
echo [build] unknown target %TARGET%
exit /b 1

:tests
echo [build] tests
cl %CFLAGS% tests\test_core.c /Fo:build\tests\ /Fe:bin\mgfe_tests.exe build\mgfe_core.lib || exit /b 1
rem the universe layer has no GL dependency: its tests link its three sources with the core (bin\mgfe_utests.exe)
cl %CFLAGS% /Isrc\universe tests\test_universe.c src\universe\universe.c src\universe\universe_jobs.c src\universe\universe_report.c /Fo:build\tests\ /Fe:bin\mgfe_utests.exe build\mgfe_core.lib || exit /b 1
if /i "%TARGET%"=="tests" goto data

:cli
echo [build] cli
cl %CFLAGS% tools\mgfe_cli.c /Fo:build\cli\ /Fe:bin\mgfe_cli.exe build\mgfe_core.lib || exit /b 1
if /i "%TARGET%"=="cli" goto data

:app
if not exist src\app\main.c (
  echo [build] app sources not present yet - skipping app
  goto cudacheck
)
echo [build] app
set "APP_SRC="
for /r src\app %%f in (*.c) do set "APP_SRC=!APP_SRC! "%%f""
for /r src\platform %%f in (*.c) do set "APP_SRC=!APP_SRC! "%%f""
for /r src\render %%f in (*.c) do set "APP_SRC=!APP_SRC! "%%f""
for /r src\ui %%f in (*.c) do set "APP_SRC=!APP_SRC! "%%f""
for /r src\audio %%f in (*.c) do set "APP_SRC=!APP_SRC! "%%f""
for /r src\universe %%f in (*.c) do set "APP_SRC=!APP_SRC! "%%f""
cl %CFLAGS% /Isrc /Isrc\platform /Isrc\render /Isrc\ui /Isrc\audio /Isrc\universe /Isrc\app !APP_SRC! /Fo:build\app\ /Fe:bin\mgfe.exe build\mgfe_core.lib opengl32.lib user32.lib gdi32.lib winmm.lib shell32.lib comdlg32.lib ole32.lib /link /SUBSYSTEM:WINDOWS || exit /b 1
if /i "%TARGET%"=="app" goto data

:cudacheck
if /i "%TARGET%"=="all" goto cuda
goto data

:cuda
where nvcc >nul 2>nul
if errorlevel 1 (
  echo [build] nvcc not found - skipping the CUDA backend; the app falls back to the CPU
  goto data
)
if not exist src\gpu\mgfe_cuda.cu ( echo [build] src\gpu\mgfe_cuda.cu missing & goto data )
echo [build] cuda
rem /MT: the CUDA runtime is linked statically (cudart_static.lib is built with /MT, i.e. LIBCMT); /MD here would
rem mix two C runtimes in one DLL (LNK4098). The host programs also use the static runtime (cl's default).
nvcc -O3 -shared -Xcompiler "/MT /O2" -Isrc\core -gencode arch=compute_86,code=sm_86 -gencode arch=compute_75,code=compute_75 -o bin\mgfe_cuda.dll src\gpu\mgfe_cuda.cu || exit /b 1
if exist bin\mgfe_cuda.exp del /q bin\mgfe_cuda.exp
if exist bin\mgfe_cuda.lib del /q bin\mgfe_cuda.lib

:data
if not exist bin\data mkdir bin\data
if exist data\*.txt copy /y data\*.txt bin\data\ >nul

:done
echo [build] ok
endlocal
