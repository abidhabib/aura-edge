@echo off
rem Builds AuraEdge.exe (needs WinLibs MinGW: winget install BrechtSanders.WinLibs.POSIX.UCRT)
setlocal
cd /d "%~dp0"
rem The user folder has a space in it, which breaks the linker: use a junction at a path without spaces.
set "T=C:\Users\Public\AuraEdgeTools\mingw64"
if not exist "%T%\bin\g++.exe" for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs*") do (
  mkdir C:\Users\Public\AuraEdgeTools 2>nul
  mklink /J "%T%" "%%D\mingw64" >nul
)
set "PATH=%T%\bin;%PATH%"
set "GXX=%T%\bin\g++.exe"
"%GXX%" -O2 -std=c++17 -municode -mwindows -static -s -Wall -Wno-unused-function -specs=nomanifest.specs -o AuraEdge.exe main.cpp ^
  -ld3d11 -ldxgi -lole32 -luuid -lwinmm -lshell32 -ladvapi32 -lgdi32 -luser32 -lcomctl32
if errorlevel 1 (echo BUILD FAILED & exit /b 1)
echo Built AuraEdge.exe
