@echo off
rem AI-VideoProtect (Windows C++ version) build script.
rem Prerequisites: Visual Studio 2022 (C++ workload) + CMake 3.20+.
rem Produces dist\AI-VideoProtect.exe (GUI) and dist\aivideoprotect.exe (CLI).
rem ffmpeg/ffprobe are NOT built here; see README.md for how to bundle
rem them (place ffmpeg.exe/ffprobe.exe in dist\ffmpeg\).
setlocal
cd /d %~dp0

where cmake >nul 2>nul
if errorlevel 1 (
  echo [error] cmake not found. Install CMake 3.20+ and Visual Studio 2022.
  exit /b 1
)

cmake -S . -B build -G "Visual Studio 17 2022" -A x64
if errorlevel 1 exit /b 1

cmake --build build --config Release
if errorlevel 1 exit /b 1

if not exist dist mkdir dist
copy /y build\Release\AI-VideoProtect.exe dist\ >nul
copy /y build\Release\aivideoprotect.exe dist\ >nul
if errorlevel 1 exit /b 1

rem Smoke test: internal verification (NumPy compatibility, embed/decode).
dist\aivideoprotect.exe --selftest
if errorlevel 1 (
  echo [error] selftest failed
  exit /b 1
)

echo.
echo Built: dist\AI-VideoProtect.exe / dist\aivideoprotect.exe
echo Next: put ffmpeg.exe and ffprobe.exe into dist\ffmpeg\ (see README),
echo       or make sure ffmpeg is on PATH.
endlocal
