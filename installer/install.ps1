# Face Login installer. Run "Install.bat" (asks for administrator once).
# Safe by design: registering the tile changes nothing until you turn it ON in Setup,
# and it never touches the normal Password / PIN sign-in.
#   -Restore : started automatically at sign-in when a Windows upgrade removed Face Login.
param([switch]$Restore)
$ErrorActionPreference = 'Stop'

$me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Start-Process powershell.exe -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`"$(if ($Restore) { ' -Restore' })"
    exit
}

$src   = $PSScriptRoot
$dst   = Join-Path $env:ProgramFiles 'FaceLogin'
$data  = Join-Path $env:ProgramData 'FaceLogin'
$clsid = '{7E773AB7-4AF8-4FCF-B1CD-60E926AF39AD}'
$dll   = Join-Path $dst 'FaceLoginCP.dll'
$home_ = Join-Path $env:LOCALAPPDATA 'FaceLogin'
$pkg   = Join-Path $home_ 'package'        # survives Windows upgrades (your own profile)
$py    = Join-Path $dst 'python\python.exe'

function Step($t) { Write-Host "`n== $t" -ForegroundColor Cyan }

if ($Restore) { Write-Host 'A Windows update removed Face Login. Restoring it...' -ForegroundColor Yellow }
try {
    foreach ($f in 'FaceLoginCP.dll', 'python\python.exe', 'app\facecheck.py') {
        if (-not (Test-Path (Join-Path $src $f))) { throw "Package incomplete: $f missing. Run build.ps1 first." }
    }

    Step 'Copying files to Program Files (admin-only write access)'
    if (Test-Path $dll) {
        # The sign-in screen may still have the old DLL loaded: move it aside instead of overwriting.
        $old = "$dll.old-$(Get-Date -Format yyyyMMddHHmmss)"
        try { Move-Item $dll $old -Force } catch { }
    }
    robocopy $src $dst /E /NFL /NDL /NJH /NJS /NP /XF install.ps1 *.old-* | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "File copy failed (robocopy $LASTEXITCODE)" }

    Step 'Creating locked data folder (SYSTEM + Administrators only)'
    New-Item -ItemType Directory -Force $data | Out-Null
    icacls $data /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' | Out-Null

    Step 'Restoring your face, password and settings from the backup (only what is missing)'
    & $py -E -s "$dst\app\backup.py" restore
    $devProfile = Join-Path $env:LOCALAPPDATA 'FaceLogin\face_profile.npz'
    if ((Test-Path $devProfile) -and -not (Test-Path "$data\face_profile.npz")) {
        Copy-Item $devProfile $data
        Write-Host 'Your face profile from the test step was copied over.'
    }

    Step 'Registry settings (face login stays OFF until you turn it on in Setup)'
    $key = 'HKLM:\SOFTWARE\FaceLogin'
    if (-not (Test-Path $key)) { New-Item $key | Out-Null }
    if ($null -eq (Get-ItemProperty $key -Name Enabled -ErrorAction SilentlyContinue)) {
        New-ItemProperty $key -Name Enabled -PropertyType DWord -Value 0 | Out-Null
    }
    Set-ItemProperty $key -Name StartCount -Value 0 -Type DWord

    Step 'Registering the Face Login sign-in option'
    $c = "HKLM:\SOFTWARE\Classes\CLSID\$clsid"
    New-Item "$c\InprocServer32" -Force | Out-Null
    Set-Item $c -Value 'FaceLogin'
    Set-Item "$c\InprocServer32" -Value $dll
    Set-ItemProperty "$c\InprocServer32" -Name ThreadingModel -Value 'Apartment'
    $p = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid"
    New-Item $p -Force | Out-Null
    Set-Item $p -Value 'FaceLogin'

    Step 'Safety task: resets the crash counter after every successful sign-in or unlock'
    $action = New-ScheduledTaskAction -Execute 'reg.exe' -Argument 'add HKLM\SOFTWARE\FaceLogin /v StartCount /t REG_DWORD /d 0 /f'
    $atLogon = New-ScheduledTaskTrigger -AtLogOn
    $cls = Get-CimClass -Namespace ROOT\Microsoft\Windows\TaskScheduler -ClassName MSFT_TaskSessionStateChangeTrigger
    $onUnlock = New-CimInstance -CimClass $cls -ClientOnly -Property @{ StateChange = 8 }   # session unlock
    $principal = New-ScheduledTaskPrincipal -UserId 'S-1-5-18' -LogonType ServiceAccount -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 1)
    Register-ScheduledTask -TaskName 'FaceLogin Sign-in Health' -Action $action -Trigger $atLogon, $onUnlock `
        -Principal $principal -Settings $settings -Force | Out-Null

    Step 'Auto-restore after big Windows updates'
    if ((Resolve-Path $src).Path.TrimEnd('\') -ne $pkg) {
        robocopy $src $pkg /MIR /NFL /NDL /NJH /NJS /NP /XF *.old-* | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "Backup copy failed (robocopy $LASTEXITCODE)" }
    }
    $run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
    Set-ItemProperty $run -Name 'FaceLogin Restore' -Value "`"$pkg\python\pythonw.exe`" -E -s `"$pkg\app\repair_check.py`""
    & $py -E -s "$dst\app\backup.py" save

    Step 'Start menu shortcut'
    $lnk = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\Face Login Setup.lnk'
    $sh = (New-Object -ComObject WScript.Shell).CreateShortcut($lnk)
    $sh.TargetPath = Join-Path $dst 'python\pythonw.exe'
    $sh.Arguments = "-E -s `"$dst\app\setup_app.py`""
    $sh.WorkingDirectory = "$dst\app"
    $sh.Save()

    if ($Restore) {
        Write-Host "`nFace Login is back. Lock the screen (Win + L) to use it." -ForegroundColor Green
        Start-Sleep 6
        exit
    }
    Write-Host "`nInstalled. Opening Face Login Setup..." -ForegroundColor Green
    Write-Host 'Your normal password / PIN sign-in is unchanged.'
    Start-Process (Join-Path $dst 'python\pythonw.exe') -ArgumentList "-E -s `"$dst\app\setup_app.py`"" -WorkingDirectory "$dst\app"
}
catch {
    Write-Host "`nINSTALL FAILED: $_" -ForegroundColor Red
    Write-Host 'Nothing on the sign-in screen was enabled. Your password/PIN sign-in is unchanged.'
}
Read-Host "`nPress Enter to close"
