param([switch]$SkipDefender)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = 'D:\StratumWorkspace'
$verRaw  = (Get-Content "$root\VERSION.txt" -Raw).Trim()
$verParts = $verRaw -split '\.'
$vMaj = [int]$verParts[0]; $vMin = [int]$verParts[1]; $vPat = [int]$verParts[2]

$zipPath  = "$root\dist\STRATUM_v${verRaw}_x64.zip"
$setupExe = "$root\dist\STRATUM-Setup-${verRaw}-x64.exe"
if (!(Test-Path $zipPath)) {
    Write-Host "Portable ZIP missing — running Package-Release.ps1 first..." -ForegroundColor Yellow
    & "$root\Package-Release.ps1"
    if ($LASTEXITCODE -ne 0) { throw "Package-Release.ps1 failed" }
}

Write-Host "=== Building Clean-Room STRATUM-Setup-${verRaw}-x64.exe ===" -ForegroundColor Cyan

$rcPath   = "$root\build\stratum_setup_gen.rc"
$resPath  = "$root\build\stratum_setup_gen.res"
$icoEsc   = "$root\ui\src\stratum.ico".Replace('\', '\\')
$manEsc   = "$root\setup\stratum_setup.manifest".Replace('\', '\\')
$zipEsc   = $zipPath.Replace('\', '\\')

@"
#include <winver.h>
1 24 "$manEsc"
101 ICON "$icoEsc"
201 RCDATA "$zipEsc"

VS_VERSION_INFO VERSIONINFO
 FILEVERSION $vMaj,$vMin,$vPat,0
 PRODUCTVERSION $vMaj,$vMin,$vPat,0
 FILEFLAGSMASK 0x3fL
 FILEFLAGS 0x0L
 FILEOS VOS_NT_WINDOWS32
 FILETYPE VFT_APP
 FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "CompanyName", "STRATUM"
            VALUE "FileDescription", "STRATUM Mod Manager Setup"
            VALUE "FileVersion", "$verRaw.0"
            VALUE "InternalName", "STRATUM-Setup"
            VALUE "OriginalFilename", "STRATUM-Setup-$verRaw-x64.exe"
            VALUE "ProductName", "STRATUM Mod Manager"
            VALUE "ProductVersion", "$verRaw"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0409, 1200
    END
END
"@ | Set-Content -Encoding ASCII $rcPath

$windres = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-windres.exe'
$cc      = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-clang++.exe'

& $windres $rcPath -O coff -o $resPath
if ($LASTEXITCODE -ne 0) { throw "windres failed for STRATUM-Setup" }

if (Test-Path $setupExe) { Remove-Item $setupExe -Force }
& $cc -municode -mwindows -std=c++20 -O2 -Wall -Wextra `
    -static-libgcc -static-libstdc++ '-Wl,-Bstatic' -lwinpthread '-Wl,-Bdynamic' `
    "$root\setup\stratum_setup.cpp" $resPath `
    -o $setupExe `
    -lkernel32 -luser32 -lgdi32 -lcomctl32 -lshell32 -lole32 -luuid -ldwmapi -lbcrypt
if ($LASTEXITCODE -ne 0) { throw "clang++ failed for STRATUM-Setup" }

# 1. Built-in --verify self-check
& $setupExe --verify
if ($LASTEXITCODE -ne 0) { throw "STRATUM-Setup --verify failed (exit=$LASTEXITCODE)" }
Write-Host "[PASS] STRATUM-Setup --verify passed" -ForegroundColor Green

# 2. Silent install E2E smoke test into isolated sandbox!
$sb = "$root\tests\setup_sandbox"
if (Test-Path $sb) { Remove-Item $sb -Recurse -Force }
$sbInst = "$sb\App"
$sbData = "$sb\Data"
try {
    $sp = Start-Process -FilePath $setupExe -ArgumentList @('--silent', "--install-dir=$sbInst", "--data-dir=$sbData", '--no-shortcuts', '--no-launch') -Wait -PassThru -NoNewWindow
    if ($sp.ExitCode -ne 0) { throw "Silent install failed with exit $($sp.ExitCode)" }
    if (!(Test-Path "$sbInst\StratumUI.exe") -or !(Test-Path "$sbInst\stratum.settings.json") -or !(Test-Path "$sbData\profiles") -or !(Test-Path "$sbData\downloads_cache")) {
        throw "Silent install missing expected binaries/settings/data folders!"
    }
    $cfg = Get-Content "$sbInst\stratum.settings.json" -Raw | ConvertFrom-Json
    if ($cfg.defaultMode -ne 'player' -or $cfg.onboardingDone -ne $false -or $cfg.profilesDir -ne "$sbData\profiles" -or $cfg.casCacheDir -ne "$sbData\downloads_cache") {
        throw "Silent install settings mismatch: $($cfg | ConvertTo-Json -Compress)"
    }
    Write-Host "[PASS] Silent install verified: StratumUI.exe + custom data dirs + defaultMode=player + onboardingDone=false!" -ForegroundColor Green
} finally {
    if (Test-Path $sb) { Remove-Item $sb -Recurse -Force -ErrorAction SilentlyContinue }
}

# 3. Windows Defender scan on STRATUM-Setup.exe (strict -DisableRemediation + "found no threats" check!)
if (-not $SkipDefender) {
    $mpCmd = 'C:\Program Files\Windows Defender\MpCmdRun.exe'
    if (Test-Path $mpCmd) {
        Write-Host "=== Windows Defender Scan on $setupExe (-DisableRemediation) ===" -ForegroundColor Yellow
        $defOut = (& $mpCmd -Scan -ScanType 3 -File $setupExe -DisableRemediation 2>&1 | Out-String)
        Write-Host $defOut.Trim()
        if ($LASTEXITCODE -ne 0 -or $defOut -notmatch 'found no threats') { throw "Windows Defender flagged $setupExe (exit=$LASTEXITCODE)" }
        Write-Host "[PASS] Windows Defender: 0 threats on STRATUM-Setup-${verRaw}-x64.exe!" -ForegroundColor Green
    }
}

$szMb = [Math]::Round((Get-Item $setupExe).Length / 1MB, 2)
$sha  = (Get-FileHash $setupExe -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("=== Installer Ready: {0} ({1} MB, SHA-256: {2}) ===" -f $setupExe, $szMb, $sha) -ForegroundColor Green
