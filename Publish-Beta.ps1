param(
    [string]$Channel = 'beta',
    [switch]$SkipDefender
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = $PSScriptRoot
$verFile = Join-Path $root 'VERSION.txt'
$secFile = Join-Path $root 'stratum.deploy.secret.json'
$chgFile     = Join-Path $root 'CHANGELOG.md'
$chgI18nFile = Join-Path $root 'CHANGELOG_I18N.json'

if (!(Test-Path $verFile)) { throw "Missing VERSION.txt" }
if (!(Test-Path $secFile)) { throw "Missing stratum.deploy.secret.json (create admin deploy secret first)" }

$version = (Get-Content $verFile -Raw).Trim()
$sec     = Get-Content $secFile -Raw | ConvertFrom-Json
$apiBase = ([string]$sec.apiBaseUrl).TrimEnd('/')
$token   = [string]$sec.adminToken
if (!$apiBase -or !$token) { throw "Invalid stratum.deploy.secret.json" }

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host "  STRATUM 1-Click Beta Publisher  |  v$version ($Channel)" -ForegroundColor Cyan
Write-Host "============================================================" -ForegroundColor Cyan

# 1. Verify core/version.h matches VERSION.txt
$vhText = Get-Content "$root\core\version.h" -Raw
if ($vhText -notmatch ('STRATUM_VERSION_STR\s+"' + [regex]::Escape($version) + '"')) {
    throw "VERSION.txt ($version) does not match core/version.h! Sync both before publishing."
}

# 2. Build clean portable release package + smoke test
$global:LASTEXITCODE = 0
& "$root\Package-Release.ps1"
if ($null -ne $LASTEXITCODE -and $LASTEXITCODE -ne 0) { throw "Package-Release.ps1 failed (exit=$LASTEXITCODE)" }

$distDir = "$root\dist\STRATUM_v${version}_x64"
$zipName = "STRATUM_v${version}_x64.zip"
$zipPath = "$root\dist\$zipName"
if (!(Test-Path $zipPath)) { throw "Expected archive missing: $zipPath" }

# 3. Secret & Cookie/Session Leak Gate (Zero API keys, admin tokens, or browser cookies allowed in dist!)
Write-Host "=== Secret & Browser Cookie Leak Audit on $distDir ===" -ForegroundColor Yellow
$leaks = Get-ChildItem -Path $distDir -Recurse -Force | Where-Object {
    ($_.Name -match '(nexus|deploy|secret|token|key\.json|webview_cache|webview_browser_cache|cookies|login data|local state)' -and $_.Name -ne 'SHA256SUMS.txt')
}
if ($leaks.Count -gt 0) {
    $names = ($leaks | ForEach-Object { $_.FullName }) -join ', '
    throw "ABORTED! Secret or browser-session files found inside dist folder: $names"
}
Write-Host "[PASS] Zero secret files or browser session/cookie caches inside portable distribution." -ForegroundColor Green

# 4. Windows Defender Gate (strict -DisableRemediation + explicit "found no threats" check!)
if (-not $SkipDefender) {
    $mpCmd = 'C:\Program Files\Windows Defender\MpCmdRun.exe'
    if (Test-Path $mpCmd) {
        Write-Host "=== Windows Defender Scan on dist & ZIP (-DisableRemediation) ===" -ForegroundColor Yellow
        $out1 = (& $mpCmd -Scan -ScanType 3 -File $distDir -DisableRemediation 2>&1 | Out-String)
        Write-Host $out1.Trim()
        if ($LASTEXITCODE -ne 0 -or $out1 -notmatch 'found no threats') { throw "Windows Defender flagged $distDir (exit=$LASTEXITCODE)" }
        $out2 = (& $mpCmd -Scan -ScanType 3 -File $zipPath -DisableRemediation 2>&1 | Out-String)
        Write-Host $out2.Trim()
        if ($LASTEXITCODE -ne 0 -or $out2 -notmatch 'found no threats') { throw "Windows Defender flagged $zipPath (exit=$LASTEXITCODE)" }
        Write-Host "[PASS] Windows Defender: 0 threats on directory and ZIP." -ForegroundColor Green
    } else {
        Write-Warning "MpCmdRun.exe not found; skipped Defender check."
    }
}

# 5. Compute SHA-256, Size, and extract Changelog for this version
$zipSha  = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$zipSize = (Get-Item $zipPath).Length
$nowIso  = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')

$i18nMap = $null
if (Test-Path $chgI18nFile) {
    $i18nMap = [IO.File]::ReadAllText($chgI18nFile, [Text.UTF8Encoding]::new($false)) | ConvertFrom-Json
}

$changelogRu = "Обновление STRATUM v$version."
$changelogEn = "STRATUM v$version ($Channel) update."
$latestByLang = [ordered]@{ ru = $changelogRu; en = $changelogEn }
$changelogEntries = @()
if (Test-Path $chgFile) {
    $chgRaw = [IO.File]::ReadAllText($chgFile, [Text.UTF8Encoding]::new($false))
    $matches = [regex]::Matches($chgRaw, '(?ms)^##\s+\[([^\]]+)\]\s*(.*?)(?=^##\s+\[|\z)')
    foreach ($m in $matches) {
        $vTag = $m.Groups[1].Value.Trim()
        $body = $m.Groups[2].Value.Trim()
        $byLang = [ordered]@{ ru = $body }
        $enNote = ''
        if ($null -ne $i18nMap -and $null -ne $i18nMap.PSObject.Properties[$vTag]) {
            $locObj = $i18nMap.PSObject.Properties[$vTag].Value
            foreach ($p in $locObj.PSObject.Properties) {
                $val = [string]$p.Value
                if ($val) {
                    $byLang[$p.Name] = $val
                    if ($p.Name -eq 'en') { $enNote = $val }
                }
            }
        }
        $entry = [ordered]@{
            version     = $vTag
            notes       = $body
            notesByLang = $byLang
        }
        if ($enNote) { $entry['notesEn'] = $enNote }
        $changelogEntries += $entry
        if ($vTag -eq $version) {
            $changelogRu = $body
            if ($enNote) { $changelogEn = $enNote }
            $latestByLang = $byLang
        }
    }
}
if ($latestByLang.Count -lt 8) {
    Write-Warning "CHANGELOG_I18N.json has fewer than 8 languages for v$version (found $($latestByLang.Count)). Update CHANGELOG_I18N.json for full localization!"
}

# 4b. Build Clean-Room Setup Installer (.exe) + Defender Scan
$setupName = "STRATUM-Setup-${version}-x64.exe"
$setupPath = "$root\dist\$setupName"
$global:LASTEXITCODE = 0
if ($SkipDefender) {
    & "$root\Build-Setup.ps1" -SkipDefender
} else {
    & "$root\Build-Setup.ps1"
}
if ($null -ne $LASTEXITCODE -and $LASTEXITCODE -ne 0) { throw "Build-Setup.ps1 failed (exit=$LASTEXITCODE)" }
if (!(Test-Path $setupPath)) { throw "Expected installer missing: $setupPath" }
$setupSha  = (Get-FileHash $setupPath -Algorithm SHA256).Hash.ToLowerInvariant()
$setupSize = (Get-Item $setupPath).Length

$downloadUrl = "$apiBase/v1/releases/$Channel/$zipName"
$setupUrl    = "$apiBase/v1/releases/$Channel/$setupName"

# 5b. Sign canonical OTA manifest payload with non-exportable Windows CNG ECDSA P-256 key
$otaKeyName = 'Stratum.OTA.ReleaseSigning.ECDSA256.v1'
$cngProv    = [System.Security.Cryptography.CngProvider]::MicrosoftSoftwareKeyStorageProvider
if (![System.Security.Cryptography.CngKey]::Exists($otaKeyName, $cngProv)) {
    throw "Missing Windows CNG OTA signing key '$otaKeyName'! Cannot publish unsigned OTA manifest."
}
$cngKey = [System.Security.Cryptography.CngKey]::Open($otaKeyName, $cngProv)
$ecdsa  = New-Object System.Security.Cryptography.ECDsaCng($cngKey)
$ecdsa.HashAlgorithm = [System.Security.Cryptography.CngAlgorithm]::Sha256
$canonicalOta = "STRATUM-OTA-V1`n$version`n$Channel`n$zipSha`n$zipSize`n$downloadUrl"
$sigBytes     = $ecdsa.SignData([Text.Encoding]::UTF8.GetBytes($canonicalOta))
$otaSigHex    = [BitConverter]::ToString($sigBytes).Replace('-', '').ToLowerInvariant()
if (!$ecdsa.VerifyData([Text.Encoding]::UTF8.GetBytes($canonicalOta), $sigBytes)) {
    $ecdsa.Dispose(); $cngKey.Dispose()
    throw "Self-verification of ECDSA P-256 OTA signature failed!"
}
$ecdsa.Dispose(); $cngKey.Dispose()
Write-Host "[PASS] Signed OTA manifest with Windows CNG ECDSA P-256 ($otaKeyName): $($otaSigHex.Substring(0, 24))..." -ForegroundColor Green

$latestObj = [ordered]@{
    version        = $version
    channel        = $Channel
    publishedAt    = $nowIso
    sha256         = $zipSha
    sizeBytes      = $zipSize
    downloadUrl    = $downloadUrl
    signatureAlg   = 'ECDSA-P256-SHA256'
    signature      = $otaSigHex
    setupFileName  = $setupName
    setupUrl       = $setupUrl
    setupSha256    = $setupSha
    setupSizeBytes = $setupSize
    changelogRu     = $changelogRu
    changelogEn     = $changelogEn
    changelogByLang = $latestByLang
}

$tmpDir = Join-Path $root 'cache\publish_tmp'
New-Item -ItemType Directory -Path $tmpDir -Force | Out-Null
$latestFile  = Join-Path $tmpDir 'latest.json'
$chgJsonFile = Join-Path $tmpDir 'changelog.json'
$hdrCfgFile  = Join-Path $tmpDir 'curl_hdr.cfg'

[IO.File]::WriteAllText($latestFile,  ($latestObj | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText($chgJsonFile, (@{ channel = $Channel; updatedAt = $nowIso; releases = $changelogEntries } | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
# Keep admin token out of command-line args & logs by passing via temp curl header file!
[IO.File]::WriteAllText($hdrCfgFile, "header = `"X-Stratum-Admin: $token`"`n", [Text.UTF8Encoding]::new($false))

try {
    Write-Host "=== Uploading $zipName ($([Math]::Round($zipSize / 1MB, 2)) MB) to R2 ($Channel) ===" -ForegroundColor Yellow
    $rZip = & curl.exe -sS --fail-with-body -K $hdrCfgFile -X PUT -H "Content-Type: application/zip" --upload-file $zipPath "$apiBase/v1/admin/releases/$Channel/$zipName"
    if ($LASTEXITCODE -ne 0) { throw "Failed uploading ZIP: $rZip" }
    Write-Host "[OK] ZIP uploaded: $rZip" -ForegroundColor Green

    Write-Host "=== Uploading $setupName ($([Math]::Round($setupSize / 1MB, 2)) MB) to R2 ($Channel) ===" -ForegroundColor Yellow
    $rExe = & curl.exe -sS --fail-with-body -K $hdrCfgFile -X PUT -H "Content-Type: application/vnd.microsoft.portable-executable" --upload-file $setupPath "$apiBase/v1/admin/releases/$Channel/$setupName"
    if ($LASTEXITCODE -ne 0) { throw "Failed uploading Setup EXE: $rExe" }
    Write-Host "[OK] Setup EXE uploaded: $rExe" -ForegroundColor Green

    Write-Host "=== Uploading changelog.json & latest.json ===" -ForegroundColor Yellow
    $rChg = & curl.exe -sS --fail-with-body -K $hdrCfgFile -X PUT -H "Content-Type: application/json; charset=utf-8" --upload-file $chgJsonFile "$apiBase/v1/admin/releases/$Channel/changelog.json"
    if ($LASTEXITCODE -ne 0) { throw "Failed uploading changelog.json: $rChg" }
    Write-Host "[OK] changelog.json uploaded: $rChg" -ForegroundColor Green

    $rLat = & curl.exe -sS --fail-with-body -K $hdrCfgFile -X PUT -H "Content-Type: application/json; charset=utf-8" --upload-file $latestFile "$apiBase/v1/admin/releases/$Channel/latest.json"
    if ($LASTEXITCODE -ne 0) { throw "Failed uploading latest.json: $rLat" }
    Write-Host "[OK] latest.json uploaded: $rLat" -ForegroundColor Green
} finally {
    Remove-Item $hdrCfgFile -Force -ErrorAction SilentlyContinue
}

# 6. Public OTA Verification
Write-Host "=== Verifying Live Public OTA Endpoint ===" -ForegroundColor Yellow
$pub = Invoke-RestMethod -Uri "$apiBase/v1/releases/$Channel/latest.json"
if ($pub.version -ne $version -or $pub.sha256 -ne $zipSha -or $pub.signature -ne $otaSigHex) {
    throw "Public latest.json mismatch! got ver=$($pub.version) sha=$($pub.sha256) sig=$($pub.signature)"
}
Write-Host ("[PASS] LIVE OTA READY (CNG ECDSA-P256 SIGNED): {0}/v1/releases/{1}/latest.json -> v{2} (SHA-256: {3})" -f $apiBase, $Channel, $pub.version, $pub.sha256) -ForegroundColor Green
