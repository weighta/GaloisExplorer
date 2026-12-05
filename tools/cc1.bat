@echo off
rem Syntax/compile check of one or more C files with the project flags (no linking).
rem   tools\cc1.bat src\core\gf.c [more files...]
setlocal enabledelayedexpansion
cd /d "%~dp0.."
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
if not defined VCINSTALLDIR (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
  call "!VSINSTALL!\VC\Auxiliary\Build\vcvars64.bat" >nul
)
if not exist build\check mkdir build\check
cl /nologo /std:c11 /O2 /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /wd4100 /wd4201 /Isrc\core /Isrc /Isrc\platform /Isrc\render /Isrc\ui /Isrc\audio /Isrc\universe /Isrc\app /c %* /Fo:build\check\
endlocal & exit /b %errorlevel%
