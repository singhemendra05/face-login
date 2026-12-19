# Builds dist\FaceLogin: the sign-in tile DLL, a private Python runtime and the app files.
#   powershell -ExecutionPolicy Bypass -File build.ps1 [-SkipNative]
param(
    [string]$Tools = "$env:LOCALAPPDATA\FaceLoginBuild",   # llvm-mingw + python embed zip live here
    [switch]$SkipNative
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$dist = Join-Path $root 'dist\FaceLogin'
$venvPy = Join-Path $root '.venv\Scripts\python.exe'
$pyVer = (& $venvPy -c "import sys;print(f'{sys.version_info[0]}{sys.version_info[1]}')").Trim()

Write-Host "== Cleaning dist" -ForegroundColor Cyan
if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
New-Item -ItemType Directory -Force "$dist\app", "$dist\python" | Out-Null

# ---------------------------------------------------------------- native (C++)
if (-not $SkipNative) {
    Write-Host "== Compiling sign-in tile (C++)" -ForegroundColor Cyan
    $llvm = Get-ChildItem $Tools -Directory -Filter 'llvm-mingw*' | Select-Object -First 1
    if (-not $llvm) { throw "llvm-mingw not found in $Tools" }
    $cxx = Join-Path $llvm.FullName 'bin\x86_64-w64-mingw32-clang++.exe'
    $src = Join-Path $root 'credential_provider'
    $out = Join-Path $root 'build'
    New-Item -ItemType Directory -Force $out | Out-Null
    $flags = '-std=c++17', '-O2', '-Wall', '-fno-exceptions', '-fno-rtti', '-static', '-DUNICODE', '-D_UNICODE'
    $libs = '-lole32', '-lshlwapi', '-lsecur32', '-lcrypt32', '-ladvapi32', '-lgdi32', '-luser32', '-luuid'

    & $cxx @flags -shared "$src\facecp.cpp" "$src\facecp.def" -o "$out\FaceLoginCP.dll" @libs
    if ($LASTEXITCODE) { throw 'DLL build failed' }
    & $cxx @flags -DFACELOGIN_TEST -shared "$src\facecp.cpp" "$src\facecp.def" -o "$out\FaceLoginCP_test.dll" @libs
    if ($LASTEXITCODE) { throw 'test DLL build failed' }
    & $cxx -std=c++17 -O2 -static -municode -DUNICODE "$src\harness.cpp" -o "$out\harness.exe" -lole32 -luuid -lgdi32
    if ($LASTEXITCODE) { throw 'harness build failed' }
    Copy-Item "$out\FaceLoginCP.dll" $dist
}

# ---------------------------------------------------------------- private Python runtime
Write-Host "== Private Python runtime" -ForegroundColor Cyan
$embedZip = Get-ChildItem $Tools -Recurse -Filter 'pyembed.zip' | Select-Object -First 1
if (-not $embedZip) { throw "Python embeddable zip not found in $Tools" }
tar -xf $embedZip.FullName -C "$dist\python"
Set-Content -Encoding ascii "$dist\python\python$pyVer._pth" @"
python$pyVer.zip
.
Lib
Lib\site-packages
..\app
"@
& $venvPy -m pip install -q --disable-pip-version-check --target "$dist\python\Lib\site-packages" -r "$root\requirements.txt"
if ($LASTEXITCODE) { throw 'pip install failed' }

# tkinter (for the Setup window) is not in the embeddable package: copy it from the base install
$base = (& $venvPy -c "import sys;print(sys.base_prefix)").Trim()
Copy-Item "$base\DLLs\_tkinter.pyd", "$base\DLLs\tcl*.dll", "$base\DLLs\tk*.dll" "$dist\python"
Get-ChildItem "$base\DLLs" -Filter 'zlib*.dll' -ErrorAction SilentlyContinue | Copy-Item -Destination "$dist\python"
Copy-Item -Recurse "$base\Lib\tkinter" "$dist\python\Lib\tkinter"
Copy-Item -Recurse "$base\tcl" "$dist\python\tcl"

# ---------------------------------------------------------------- app files
Write-Host "== App files" -ForegroundColor Cyan
Copy-Item -Recurse "$root\face_core", "$root\models" "$dist\app"
Copy-Item "$root\enroll.py", "$root\verify.py", "$root\facecheck.py", "$root\setup_app.py", "$root\backup.py", "$root\repair_check.py" "$dist\app"
Get-ChildItem "$dist\app" -Recurse -Directory -Filter '__pycache__' | Remove-Item -Recurse -Force
Copy-Item "$root\installer\*" $dist

Write-Host "== Self-test of the runtime" -ForegroundColor Cyan
& "$dist\python\python.exe" -E -s -c "import cv2, numpy, tkinter, face_core.check; print('runtime OK: opencv', cv2.__version__, '| tk', tkinter.TkVersion)"
if ($LASTEXITCODE) { throw 'runtime self-test failed' }
Write-Host "Built: $dist" -ForegroundColor Green
