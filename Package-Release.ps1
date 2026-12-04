$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = $PSScriptRoot
$verRaw  = if (Test-Path "$root\VERSION.txt") { (Get-Content "$root\VERSION.txt" -Raw).Trim() } else { '1.0.0' }
$version = "v$verRaw"
$distDir = "$root\dist\STRATUM_${version}_x64"
$zipPath = "$root\dist\STRATUM_${version}_x64.zip"

Write-Host "=== Packaging Clean Portable Release: STRATUM $version x64 ===" -ForegroundColor Cyan

if (Test-Path $distDir) { Remove-Item $distDir -Recurse -Force }
if (Test-Path $zipPath) { Remove-Item $zipPath -Force }

# 1. Create clean directory layout (ZERO test probes, ZERO dev toolchains, ZERO personal profiles!)
foreach ($sub in @(
    $distDir,
    "$distDir\ui\web\locales",
    "$distDir\ui\web\assets",
    "$distDir\engines",
    "$distDir\docs",
    "$distDir\profiles"
)) { New-Item -ItemType Directory -Force -Path $sub | Out-Null }

# 2. Copy ONLY production binaries
foreach ($bin in @(
    'StratumUI.exe',
    'WebView2Loader.dll',
    'StratumVFS_x64.dll',
    'StratumRun.exe',
    'StratumPack.exe'
)) {
    Copy-Item "$root\build\$bin" "$distDir\$bin" -Force
}

# 3. Copy Web UI assets (all top-level .html/.css/.js so new UI files are never missed) + all 8 locale JSON packs
Get-ChildItem -Path "$root\ui\web" -File | Where-Object { $_.Extension -in @('.html', '.css', '.js') } | ForEach-Object {
    Copy-Item $_.FullName "$distDir\ui\web\$($_.Name)" -Force
}
Copy-Item "$root\ui\web\locales\*.json" "$distDir\ui\web\locales\" -Force
if (Test-Path "$root\ui\web\assets") {
    Copy-Item "$root\ui\web\assets\*" "$distDir\ui\web\assets\" -Force
}

# 4. Copy Open Engine Catalog, Tool Hub Catalog, Tweak Studio Schemas & Documentation
Copy-Item "$root\engines\catalog.json" "$distDir\engines\catalog.json" -Force
if (Test-Path "$root\engines\tools_catalog.json") {
    Copy-Item "$root\engines\tools_catalog.json" "$distDir\engines\tools_catalog.json" -Force
}
if (Test-Path "$root\engines\tweaks") {
    New-Item -ItemType Directory -Force -Path "$distDir\engines\tweaks" | Out-Null
    Copy-Item "$root\engines\tweaks\*.json" "$distDir\engines\tweaks\" -Force
}
Copy-Item "$root\README.md" "$distDir\README.md" -Force
if (Test-Path "$root\CHANGELOG.md") { Copy-Item "$root\CHANGELOG.md" "$distDir\CHANGELOG.md" -Force }
if (Test-Path "$root\VERSION.txt")  { Copy-Item "$root\VERSION.txt" "$distDir\VERSION.txt" -Force }
Copy-Item "$root\docs\FORMATS.md" "$distDir\docs\FORMATS.md" -Force

# 5. Create 1-click portable launcher script
@"
@echo off
cd /d "%~dp0"
start "" "%~dp0StratumUI.exe"
"@ | Set-Content -Encoding ASCII "$distDir\Launch_Stratum.cmd"

# 6. Generate SHA256SUMS.txt for all binaries
$sums = @()
foreach ($bin in @('StratumUI.exe', 'WebView2Loader.dll', 'StratumVFS_x64.dll', 'StratumRun.exe', 'StratumPack.exe')) {
    $h = (Get-FileHash "$distDir\$bin" -Algorithm SHA256).Hash.ToLowerInvariant()
    $sums += "$h  $bin"
}
[System.IO.File]::WriteAllText("$distDir\SHA256SUMS.txt", ($sums -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))

# 7. Smoke-test the packaged portable StratumUI.exe directly FROM INSIDE $distDir!
Write-Host '=== Portable Release Smoke Test (running StratumUI.exe from dist folder) ===' -ForegroundColor Yellow
$distUrl = "$distDir\ui\server_url.txt"
if (Test-Path $distUrl) { Remove-Item $distUrl -Force }
$p = Start-Process -FilePath "$distDir\StratumUI.exe" -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
try {
    $dl = (Get-Date).AddSeconds(10)
    while (!(Test-Path $distUrl) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $distUrl)) { throw "Portable StratumUI.exe failed to bind inside $distDir" }
    $uri = [Uri]((Get-Content $distUrl -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }
    $eng  = Invoke-RestMethod -Uri "$base/api/engines" -Headers $hdrs
    $locs = Invoke-RestMethod -Uri "$base/api/locales" -Headers $hdrs
    $cfg  = Invoke-RestMethod -Uri "$base/api/settings" -Headers $hdrs
    if ($eng.totalCount -lt 14 -or $locs.locales.Count -lt 8 -or -not ($cfg.system.stratumVersion -like "$verRaw*")) {
        throw "Portable release API check mismatch: engines=$($eng.totalCount), locales=$($locs.locales.Count), ver=$($cfg.system.stratumVersion), expected=$verRaw*"
    }
    Write-Host ("[PASS] Portable dist verified: v{0}, {1} engines ({2} detected), {3} locales, workspace={4}" -f $cfg.system.stratumVersion, $eng.totalCount, $eng.detectedCount, $locs.locales.Count, $cfg.system.workspacePath) -ForegroundColor Green
} finally {
    if ($p -and !$p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    Remove-Item $distUrl -Force -ErrorAction SilentlyContinue
    Remove-Item "$distDir\stratum.settings.json" -Force -ErrorAction SilentlyContinue
}

# 8. Compress clean ZIP archive
Compress-Archive -Path "$distDir\*" -DestinationPath $zipPath -Force
$zipMb = [Math]::Round((Get-Item $zipPath).Length / 1MB, 2)
$zipSha = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("=== Release Archive Ready: {0} ({1} MB, SHA-256: {2}) ===" -f $zipPath, $zipMb, $zipSha) -ForegroundColor Green
