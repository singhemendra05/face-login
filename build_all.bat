@echo off
cd /d "%~dp0"
echo == Step 1: unpacking the C++ compiler (one time, takes a minute)
if exist "%LOCALAPPDATA%\FaceLoginBuild\llvm-mingw-*" (
    echo    already unpacked
) else (
    "%SystemRoot%\System32\tar.exe" -xf "%LOCALAPPDATA%\FaceLoginBuild\dl\llvm-mingw.zip" -C "%LOCALAPPDATA%\FaceLoginBuild"
    if errorlevel 1 ( echo UNPACK FAILED & pause & exit /b 1 )
)
echo.
echo == Step 2: building Face Login
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1"
echo.
pause
