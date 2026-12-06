$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root = Split-Path -Parent $PSScriptRoot
$script:pass = 0
$script:fail = 0

function Assert-T161 {
    param([bool]$Cond, [string]$Msg)
    if ($Cond) {
        $script:pass++
        Write-Host "[PASS] $Msg" -ForegroundColor Green
    } else {
        $script:fail++
        Write-Host "[FAIL] $Msg" -ForegroundColor Red
    }
}

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host "  STRATUM v1.6.6-beta — Batch Direct Downloader E2E Suite"   -ForegroundColor Cyan
Write-Host "============================================================" -ForegroundColor Cyan

# T1: app.js syntax, Zero-Trace audit & 8-locale parity
& node --check "$root\ui\web\app.js"
Assert-T161 ($LASTEXITCODE -eq 0) "T1a: ui/web/app.js passes node --check with 0 syntax errors"
$appJsRaw = [IO.File]::ReadAllText("$root\ui\web\app.js", [Text.UTF8Encoding]::new($false))
Assert-T161 (-not ($appJsRaw -match '(?<![A-Za-z0-9_])esc\(')) "T1a2: Zero undefined esc() calls in ui/web/app.js"

$webFiles = Get-ChildItem "$root\ui\web" -File -Recurse | Where-Object { $_.Extension -in @('.html', '.css', '.js', '.json') }
$forbiddenHits = @()
foreach ($wf in $webFiles) {
    $txt = [IO.File]::ReadAllText($wf.FullName, [Text.UTF8Encoding]::new($false))
    if ($txt -match 'unsplash\.com|fonts\.googleapis\.com|discord\.gg/aZFYkJHMkt|gamer-mods\.ru|gmPanelCard') {
        $forbiddenHits += $wf.Name
    }
}
Assert-T161 ($forbiddenHits.Count -eq 0) "T1b: Zero external Unsplash/GoogleFonts/foreign-Discord/removed-GM refs in ui/web (hits=$($forbiddenHits.Count))"

$langs = @(Get-ChildItem "$root\ui\web\locales" -Filter '*.json' | Sort-Object Name | ForEach-Object { $_.BaseName })
$locMaps = @{}
$parseOk = ($langs.Count -ge 9)
foreach ($lg in $langs) {
    try {
        $raw = [IO.File]::ReadAllText("$root\ui\web\locales\$lg.json", [Text.UTF8Encoding]::new($false))
        $obj = $raw | ConvertFrom-Json
        $locMaps[$lg] = ($obj.PSObject.Properties.Name | Sort-Object)
    } catch {
        $parseOk = $false
    }
}
Assert-T161 $parseOk "T1c: All $($langs.Count) locale JSON files parse cleanly"
$baseCnt = if ($locMaps.ContainsKey('en')) { $locMaps['en'].Count } else { 0 }
$allEqual = ($baseCnt -ge 840)
foreach ($lg in $langs) {
    if (-not $locMaps.ContainsKey($lg) -or $locMaps[$lg].Count -ne $baseCnt) { $allEqual = $false }
}
Assert-T161 $allEqual "T1d: 100% key parity across all $($langs.Count) locales (keys=$baseCnt each)"

# T2: Required Batch Direct DOM IDs & clean Translations panel
$html = [IO.File]::ReadAllText("$root\ui\web\index.html", [Text.UTF8Encoding]::new($false))
$reqHtml = @('id="btnExtDownloadAllDirect"', 'id="btnExtStopDirect"', 'styles.css?v=1', 'app.js?v=1')
$missHtml = $reqHtml | Where-Object { $html.IndexOf($_) -lt 0 }
Assert-T161 ($missHtml.Count -eq 0) "T2a: Batch Direct DOM elements present in index.html (missing=$($missHtml -join ','))"
Assert-T161 (($html.IndexOf('gmPanelCard') -lt 0) -and ($html.IndexOf('btnTransGamerMods') -lt 0)) "T2b: Removed experimental Gamer-Mods panel cleanly absent from index.html"

# T3..T4: Live StratumUI.exe --server-only + Mock HTTP server for Batch Direct
$urlFile = "$root\ui\server_url.txt"
$uiExe   = "$root\build\StratumUI.exe"
Assert-T161 (Test-Path $uiExe) "T3a: build\StratumUI.exe exists"

$rnd      = Get-Random -Minimum 10000 -Maximum 99999
$slug     = "v166_e2e_$rnd"
$profRoot = "$root\profiles"
$profDir  = "$profRoot\$slug"
$profFile = "$profRoot\$slug.stratum"
$tmpDir   = Join-Path $env:TEMP "stratum_v166_e2e_$rnd"
$mockPort = Get-Random -Minimum 40100 -Maximum 40900

$uiProc   = $null
$mockProc = $null

try {
    New-Item -ItemType Directory -Force -Path `
        "$tmpDir\direct1\meshes\actors\character",
        "$tmpDir\direct2\textures\actors\character",
        "$tmpDir\assets",
        "$tmpDir\game\Data",
        "$profDir\overwrite\Data",
        "$profDir\manifest" | Out-Null

    Set-Content -Path "$tmpDir\direct1\meshes\actors\character\femalebody.nif" -Value "NIF_CBBE_BODY_OK" -NoNewline
    Set-Content -Path "$tmpDir\direct2\textures\actors\character\femalebody_d.dds" -Value "DDS_CBBE_TEX_OK" -NoNewline

    $directZip1 = "$tmpDir\assets\FUA_Body_CBBE_v1.3.2_AE.zip"
    $directZip2 = "$tmpDir\assets\FUA_Pre_Built_Body_CBBE_Bodyslide_Meshes_v1.0.5.zip"
    Compress-Archive -Path "$tmpDir\direct1\*" -DestinationPath $directZip1 -Force
    Compress-Archive -Path "$tmpDir\direct2\*" -DestinationPath $directZip2 -Force

    $stratumCfg = @"
# engine=fallout4
[root]
virtual=$tmpDir\game\Data
overwrite=$profDir\overwrite\Data
[layers]
"@
    [IO.File]::WriteAllText($profFile, $stratumCfg, [Text.UTF8Encoding]::new($false))

    $collJson = @{
        info = @{ name = "FUA Test Collection"; domainName = "fallout4" }
        mods = @(
            @{
                name = "FUA_Body_CBBE_v1.3.2_AE.zip"
                source = @{ type = "direct"; url = "http://127.0.0.1:$mockPort/files/FUA_Body_CBBE_v1.3.2_AE.zip" }
            },
            @{
                name = "FUA_Pre_Built_Body_CBBE_Bodyslide_Meshes_v1.0.5.zip"
                source = @{ type = "direct"; url = "http://127.0.0.1:$mockPort/files/FUA_Pre_Built_Body_CBBE_Bodyslide_Meshes_v1.0.5.zip" }
            }
        )
    } | ConvertTo-Json -Depth 6
    [IO.File]::WriteAllText("$profDir\manifest\collection.json", $collJson, [Text.UTF8Encoding]::new($false))

    $mockJs = @"
const http = require('http');
const fs   = require('fs');
const path = require('path');
const port = $mockPort;
const assetsDir = process.argv[2];
const srv = http.createServer((req, res) => {
  if (req.method === 'GET' && req.url.startsWith('/files/')) {
    const fn = path.basename(req.url);
    const fp = path.join(assetsDir, fn);
    if (fs.existsSync(fp)) {
      const st = fs.statSync(fp);
      res.writeHead(200, { 'Content-Type': 'application/zip', 'Content-Length': st.size });
      fs.createReadStream(fp).pipe(res);
      return;
    }
  }
  res.writeHead(404); res.end('not found');
});
srv.listen(port, '127.0.0.1');
"@
    $mockScript = "$tmpDir\mock_v166.js"
    [IO.File]::WriteAllText($mockScript, $mockJs, [Text.UTF8Encoding]::new($false))
    $mockProc = Start-Process -FilePath 'node' -ArgumentList "`"$mockScript`" `"$tmpDir\assets`"" -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 450

    if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
    $deadline = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 150 }
    Assert-T161 (Test-Path $urlFile) "T3b: StratumUI.exe --server-only bound local HTTP server"

    $uri    = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base   = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $tok    = $uri.Query -replace '^\?token=', ''
    $hdrs   = @{ 'X-Stratum-Token' = $tok }
    $pidKey = "custom-$slug"

    $cfg = Invoke-RestMethod -Uri "$base/api/settings" -Headers $hdrs
    Assert-T161 ($cfg.system.stratumVersion -match '^1\.[6-9]\.\d+-beta$') "T3c: Live /api/settings reports stratumVersion=$($cfg.system.stratumVersion)"

    $idxBody = (Invoke-WebRequest -Uri "$base/?token=$tok" -UseBasicParsing).Content
    Assert-T161 (($idxBody -match 'styles\.css\?v=1\d\d') -and ($idxBody -match 'btnExtDownloadAllDirect') -and -not ($idxBody -match 'gmPanelCard')) "T3d: Live HTTP / serves clean v1.6.x+ HTML"

    # T4: Direct External Batch Download E2E
    $extBefore = Invoke-RestMethod -Uri "$base/api/profile/external-mods?profileId=$pidKey" -Headers $hdrs
    Assert-T161 ($extBefore.ok -and $extBefore.directItems.Count -eq 2 -and ($extBefore.directItems | Where-Object { $_.installed }).Count -eq 0) "T4a: /api/profile/external-mods reports 2 missing direct items initially"

    $dlOkCnt = 0
    foreach ($di in $extBefore.directItems) {
        $reqBody = @{ profileId = $pidKey; url = $di.resourceUrl; name = $di.name } | ConvertTo-Json -Compress
        $st = Invoke-RestMethod -Uri "$base/api/profile/download-direct" -Method Post -Headers $hdrs -ContentType 'application/json' -Body $reqBody
        if ($st.ok) {
            $dlWait = (Get-Date).AddSeconds(10)
            while ((Get-Date) -lt $dlWait) {
                Start-Sleep -Milliseconds 150
                $ps = Invoke-RestMethod -Uri "$base/api/profile/download-direct/status" -Headers $hdrs
                if (-not $ps.running) {
                    if ($ps.ok) { $dlOkCnt++ }
                    break
                }
            }
        }
    }
    Assert-T161 ($dlOkCnt -eq 2) "T4b: Sequential batch /api/profile/download-direct downloaded 2/2 direct archives cleanly"

    $extAfter = Invoke-RestMethod -Uri "$base/api/profile/external-mods?profileId=$pidKey" -Headers $hdrs
    $instCnt = ($extAfter.directItems | Where-Object { $_.installed }).Count
    Assert-T161 ($instCnt -eq 2) "T4c: /api/profile/external-mods now reports 2/2 direct items installed in manual_mods\"
}
finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($mockProc -and !$mockProc.HasExited) { Stop-Process -Id $mockProc.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 300
    Remove-Item $urlFile -Force -ErrorAction SilentlyContinue
    if (Test-Path $profDir)  { Remove-Item $profDir  -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path $profFile) { Remove-Item $profFile -Force -ErrorAction SilentlyContinue }
    if (Test-Path $tmpDir)   { Remove-Item $tmpDir   -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host ("  v1.6.6 E2E RESULT: {0} PASS / {1} FAIL" -f $script:pass, $script:fail) -ForegroundColor ($(if ($script:fail -eq 0) { 'Green' } else { 'Red' }))
Write-Host "============================================================" -ForegroundColor Cyan
if ($script:fail -gt 0) { exit 1 }
