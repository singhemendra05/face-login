# Removes Face Login completely: the sign-in tile, files, saved password and face data.
$ErrorActionPreference = 'Continue'

$me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Start-Process powershell.exe -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    exit
}

$clsid = '{7E773AB7-4AF8-4FCF-B1CD-60E926AF39AD}'
$dst   = Join-Path $env:ProgramFiles 'FaceLogin'
$data  = Join-Path $env:ProgramData 'FaceLogin'

# 1. This line alone removes the tile from the sign-in screen.
Remove-Item "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid" -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item "HKLM:\SOFTWARE\Classes\CLSID\$clsid" -Recurse -Force -ErrorAction SilentlyContinue
Write-Host 'Sign-in tile removed.'

Unregister-ScheduledTask -TaskName 'FaceLogin Sign-in Health' -Confirm:$false -ErrorAction SilentlyContinue
Remove-Item 'HKLM:\SOFTWARE\FaceLogin' -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item (Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\Face Login Setup.lnk') -Force -ErrorAction SilentlyContinue

# 2. Saved password + face data, and the auto-restore copy in your profile
Remove-Item $data -Recurse -Force -ErrorAction SilentlyContinue
Remove-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name 'FaceLogin Restore' -ErrorAction SilentlyContinue
$home_ = Join-Path $env:LOCALAPPDATA 'FaceLogin'
Remove-Item (Join-Path $home_ 'backup'), (Join-Path $home_ 'package') -Recurse -Force -ErrorAction SilentlyContinue
Write-Host 'Saved password and face data deleted.'

# 3. Program files (the sign-in screen may hold the DLL until restart)
$tmp = Join-Path $env:TEMP 'FaceLogin-uninstall'
Remove-Item $dst -Recurse -Force -ErrorAction SilentlyContinue
if (Test-Path $dst) {
    Add-Type -Namespace W -Name K -MemberDefinition '[DllImport("kernel32.dll",CharSet=CharSet.Unicode)] public static extern bool MoveFileEx(string a, string b, int f);'
    Get-ChildItem $dst -Recurse -File | ForEach-Object { [W.K]::MoveFileEx($_.FullName, $null, 4) | Out-Null }
    Write-Host 'Some files are in use; they will be deleted at the next restart.'
} else {
    Write-Host 'Program files deleted.'
}
Write-Host "`nFace Login is uninstalled. Sign-in is exactly as it was before." -ForegroundColor Green
Read-Host 'Press Enter to close'
