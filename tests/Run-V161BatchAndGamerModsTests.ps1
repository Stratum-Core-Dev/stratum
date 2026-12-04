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
Write-Host "  STRATUM v1.6.1-beta — Batch Direct + Gamer-Mods E2E Suite" -ForegroundColor Cyan
Write-Host "============================================================" -ForegroundColor Cyan

# T1: app.js syntax, undefined-esc guard, Zero-Trace audit & 8-locale parity
& node --check "$root\ui\web\app.js"
Assert-T161 ($LASTEXITCODE -eq 0) "T1a: ui/web/app.js passes node --check with 0 syntax errors"
$appJsRaw = [IO.File]::ReadAllText("$root\ui\web\app.js", [Text.UTF8Encoding]::new($false))
Assert-T161 (-not ($appJsRaw -match '(?<![A-Za-z0-9_])esc\(')) "T1a2: Zero undefined esc() calls in ui/web/app.js (uses escHtml)"

$webFiles = Get-ChildItem "$root\ui\web" -File -Recurse | Where-Object { $_.Extension -in @('.html', '.css', '.js', '.json') }
$forbiddenHits = @()
foreach ($wf in $webFiles) {
    $txt = [IO.File]::ReadAllText($wf.FullName, [Text.UTF8Encoding]::new($false))
    if ($txt -match 'unsplash\.com|fonts\.googleapis\.com|discord\.gg/aZFYkJHMkt') {
        $forbiddenHits += $wf.Name
    }
}
Assert-T161 ($forbiddenHits.Count -eq 0) "T1b: Zero external Unsplash/GoogleFonts/foreign-Discord URLs in ui/web (hits=$($forbiddenHits.Count))"

$langs = @('en', 'ru', 'de', 'es', 'fr', 'ja', 'pl', 'zh-CN')
$locMaps = @{}
$parseOk = $true
foreach ($lg in $langs) {
    try {
        $raw = [IO.File]::ReadAllText("$root\ui\web\locales\$lg.json", [Text.UTF8Encoding]::new($false))
        $obj = $raw | ConvertFrom-Json
        $locMaps[$lg] = ($obj.PSObject.Properties.Name | Sort-Object)
    } catch {
        $parseOk = $false
    }
}
Assert-T161 $parseOk "T1c: All 8 locale JSON files parse cleanly"
$baseCnt = if ($locMaps.ContainsKey('en')) { $locMaps['en'].Count } else { 0 }
$allEqual = ($baseCnt -ge 865)
foreach ($lg in $langs) {
    if (-not $locMaps.ContainsKey($lg) -or $locMaps[$lg].Count -ne $baseCnt) { $allEqual = $false }
}
Assert-T161 $allEqual "T1d: 100% key parity across all 8 locales (keys=$baseCnt each)"

# T2: Required v1.6.1 DOM IDs & CSS rules
$html = [IO.File]::ReadAllText("$root\ui\web\index.html", [Text.UTF8Encoding]::new($false))
$css  = [IO.File]::ReadAllText("$root\ui\web\styles.css", [Text.UTF8Encoding]::new($false))
$reqHtml = @(
    'id="btnExtDownloadAllDirect"', 'id="btnExtStopDirect"',
    'id="btnTransGamerMods"', 'id="gmPanelCard"', 'id="gmCatBadge"',
    'id="gmSearchInput"', 'id="btnGmSearchManual"', 'id="btnGmAutoScan"',
    'id="btnGmStopScan"', 'id="btnGmLoginSite"',
    'id="btnGmOpenDir"', 'id="btnGmOpenBrowser"', 'id="btnGmApplyPending"',
    'id="gmMatchesList"', 'styles.css?v=165', 'app.js?v=165'
)
$missHtml = $reqHtml | Where-Object { $html.IndexOf($_) -lt 0 }
Assert-T161 ($missHtml.Count -eq 0) "T2a: All v1.6.1 Batch Direct & Gamer-Mods DOM elements present in index.html (missing=$($missHtml -join ','))"

$reqCss = @('.gm-panel-card', '.gm-row', '.gm-score-pill', '.gm-pending-pulse', '.gm-list')
$missCss = $reqCss | Where-Object { $css.IndexOf($_) -lt 0 }
Assert-T161 ($missCss.Count -eq 0) "T2b: All v1.6.1 Gamer-Mods CSS classes present in styles.css"

# T3..T6: Live StratumUI.exe --server-only + Mock HTTP servers
$urlFile = "$root\ui\server_url.txt"
$uiExe   = "$root\build\StratumUI.exe"
Assert-T161 (Test-Path $uiExe) "T3a: build\StratumUI.exe exists"

$rnd      = Get-Random -Minimum 10000 -Maximum 99999
$slug     = "v161_e2e_$rnd"
$profRoot = "$root\profiles"
$profDir  = "$profRoot\$slug"
$profFile = "$profRoot\$slug.stratum"
$tmpDir   = Join-Path $env:TEMP "stratum_v161_e2e_$rnd"
$mockPort = Get-Random -Minimum 40100 -Maximum 40900

$uiProc   = $null
$mockProc = $null

try {
    # Prepare sandbox Fallout 4 profile + assets + mock server
    New-Item -ItemType Directory -Force -Path `
        "$tmpDir\direct1\meshes\actors\character",
        "$tmpDir\direct2\textures\actors\character",
        "$tmpDir\gm_arc1\Data\Strings",
        "$tmpDir\gm_arc1\Data\Interface\Translations",
        "$tmpDir\gm_arc2\Data\Interface\Translations",
        "$tmpDir\assets",
        "$tmpDir\game\Data",
        "$profDir\overwrite\Data",
        "$profDir\manifest",
        "$profDir\mods\Sim_Settlements_2_v3.3.1_f47976\Scripts",
        "$profDir\translations_dl" | Out-Null

    Set-Content -Path "$tmpDir\direct1\meshes\actors\character\femalebody.nif" -Value "NIF_CBBE_BODY_OK" -NoNewline
    Set-Content -Path "$tmpDir\direct2\textures\actors\character\femalebody_d.dds" -Value "DDS_CBBE_TEX_OK" -NoNewline
    Set-Content -Path "$tmpDir\gm_arc1\Data\Strings\SS2_ru.STRINGS" -Value "STRINGS_RU_SS2_OK" -NoNewline
    Set-Content -Path "$tmpDir\gm_arc1\Data\Interface\Translations\SS2_ru.txt" -Value "SS2_KEY`tСимулятор поселений 2" -Encoding Unicode
    Set-Content -Path "$tmpDir\gm_arc2\Data\Interface\Translations\HUDFramework_ru.txt" -Value "HUD_KEY`tИнтерфейс HUD" -Encoding Unicode
    Set-Content -Path "$profDir\mods\Sim_Settlements_2_v3.3.1_f47976\Scripts\SS2_Main.pex" -Value "PEX_DUMMY" -NoNewline

    $directZip1 = "$tmpDir\assets\FUA_Body_CBBE_v1.3.2_AE.zip"
    $directZip2 = "$tmpDir\assets\FUA_Pre_Built_Body_CBBE_Bodyslide_Meshes_v1.0.5.zip"
    Compress-Archive -Path "$tmpDir\direct1\*" -DestinationPath $directZip1 -Force
    Compress-Archive -Path "$tmpDir\direct2\*" -DestinationPath $directZip2 -Force

    # Translation archives placed in translations_dl (1 .zip + 1 .7z if 7z exists else .zip)
    $gmZip1 = "$profDir\translations_dl\SimSettlements2_RU.zip"
    Compress-Archive -Path "$tmpDir\gm_arc1\*" -DestinationPath $gmZip1 -Force

    $szExe = @(
        "$root\tools\7z.exe", "$root\tools\7za.exe",
        'C:\Program Files\7-Zip\7z.exe', 'C:\Program Files (x86)\7-Zip\7z.exe'
    ) | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($szExe) {
        $gmArc2 = "$profDir\translations_dl\HudFramework_RU.7z"
        & $szExe a -y $gmArc2 "$tmpDir\gm_arc2\*" | Out-Null
    } else {
        $gmArc2 = "$profDir\translations_dl\HudFramework_RU.zip"
        Compress-Archive -Path "$tmpDir\gm_arc2\*" -DestinationPath $gmArc2 -Force
    }

    # Profile .stratum + collection.json declaring the 2 direct external mods
    $stratumCfg = @"
# engine=fallout4
[root]
virtual=$tmpDir\game\Data
overwrite=$profDir\overwrite\Data
[layers]
layer=$profDir\mods\Sim_Settlements_2_v3.3.1_f47976
"@
    [IO.File]::WriteAllText($profFile, $stratumCfg, [Text.UTF8Encoding]::new($false))

    $collJson = @{
        info = @{ name = "FUA Test Collection"; domainName = "fallout4" }
        mods = @(
            @{
                name = "FUA_Body_CBBE_v1.3.2_AE.zip"
                source = @{
                    type = "direct"
                    url  = "http://127.0.0.1:$mockPort/files/FUA_Body_CBBE_v1.3.2_AE.zip"
                }
            },
            @{
                name = "FUA_Pre_Built_Body_CBBE_Bodyslide_Meshes_v1.0.5.zip"
                source = @{
                    type = "direct"
                    url  = "http://127.0.0.1:$mockPort/files/FUA_Pre_Built_Body_CBBE_Bodyslide_Meshes_v1.0.5.zip"
                }
            }
        )
    } | ConvertTo-Json -Depth 6
    [IO.File]::WriteAllText("$profDir\manifest\collection.json", $collJson, [Text.UTF8Encoding]::new($false))

    # Start combined Node.js mock server (Direct Releases + Gamer-Mods.ru POST /load/)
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
    res.writeHead(404); res.end('missing file');
    return;
  }
  if (req.method === 'POST' && req.url === '/load/') {
    let body = '';
    req.on('data', c => body += c);
    req.on('end', () => {
      const html = '<html><body>' +
        '<div class="eTitle"><a href="/load/fallout_4/gejmplej/sim_settlements_2/128-1-0-11234">Sim Settlements 2 &#124; Симулятор поселений 2</a></div>' +
        '<div class="eTitle"><a href="/load/skyrim_se/gejmplej/sim_settlements_skyrim/150-1-0-99999">Sim Settlements Skyrim Edition</a></div>' +
        '</body></html>';
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      res.end(html);
    });
    return;
  }
  res.writeHead(404); res.end('not found');
});
srv.listen(port, '127.0.0.1');
"@
    $mockScript = "$tmpDir\mock_v161.js"
    [IO.File]::WriteAllText($mockScript, $mockJs, [Text.UTF8Encoding]::new($false))
    $mockProc = Start-Process -FilePath 'node' -ArgumentList "`"$mockScript`" `"$tmpDir\assets`"" -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 500

    # Launch StratumUI.exe --server-only
    if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
    $deadline = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 150 }
    Assert-T161 (Test-Path $urlFile) "T3b: StratumUI.exe --server-only bound local HTTP server"

    $uri  = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $tok  = $uri.Query -replace '^\?token=', ''
    $hdrs = @{ 'X-Stratum-Token' = $tok }
    $pidKey = "custom-$slug"

    $cfg = Invoke-RestMethod -Uri "$base/api/settings" -Headers $hdrs
    Assert-T161 ($cfg.system.stratumVersion -match '^1\.[6-9]\.\d+-beta$') "T3c: Live /api/settings reports stratumVersion=$($cfg.system.stratumVersion)"

    $idxBody = (Invoke-WebRequest -Uri "$base/?token=$tok" -UseBasicParsing).Content
    Assert-T161 (($idxBody -match 'styles\.css\?v=16\d') -and ($idxBody -match 'btnExtDownloadAllDirect') -and ($idxBody -match 'gmPanelCard') -and ($idxBody -match 'btnGmLoginSite')) "T3d: Live HTTP / serves v1.6.x HTML with Batch Direct & Gamer-Mods UI + direct Login button"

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

    # T5: Gamer-Mods.ru Manual & Auto-Scan Search E2E
    $gmManBody = @{
        profileId  = $pidKey
        query      = "Sim Settlements 2"
        customHost = "http://127.0.0.1:$mockPort"
    } | ConvertTo-Json -Compress
    $gmMan = Invoke-RestMethod -Uri "$base/api/translations/gamermods/search" -Method Post -Headers $hdrs -ContentType 'application/json' -Body $gmManBody
    Assert-T161 ($gmMan.ok -and $gmMan.mode -eq 'manual' -and $gmMan.category -eq '/load/fallout_4/' -and $gmMan.matches.Count -eq 1) "T5a: Gamer-Mods manual search filtered strictly to /load/fallout_4/ (Skyrim hit excluded, matches=$($gmMan.matches.Count))"
    Assert-T161 ($gmMan.matches[0].gmTitle -eq 'Sim Settlements 2 | Симулятор поселений 2') "T5b: HTML entity &#124; & UTF-8 Cyrillic decoded cleanly ('$($gmMan.matches[0].gmTitle)')"

    $gmAutoBody = @{
        profileId  = $pidKey
        query      = ""
        maxMods    = 15
        customHost = "http://127.0.0.1:$mockPort"
    } | ConvertTo-Json -Compress
    $gmAuto = Invoke-RestMethod -Uri "$base/api/translations/gamermods/search" -Method Post -Headers $hdrs -ContentType 'application/json' -Body $gmAutoBody
    Assert-T161 ($gmAuto.ok -and $gmAuto.mode -eq 'auto' -and $gmAuto.scannedMods -ge 1 -and $gmAuto.matches.Count -eq 1 -and $gmAuto.matches[0].score -ge 85) "T5c: Gamer-Mods auto-scan matched active mod 'Sim_Settlements_2_v3.3.1_f47976' (score=$($gmAuto.matches[0].score)%)"

    # T6: Gamer-Mods.ru Pending Check + 1-Click Extract, Unwrap & Safe VFS Mount E2E
    $pendBefore = Invoke-RestMethod -Uri "$base/api/translations/gamermods/pending?profileId=$pidKey" -Headers $hdrs
    Assert-T161 ($pendBefore.ok -and $pendBefore.count -eq 2 -and $pendBefore.siteUrl -eq 'https://gamer-mods.ru/load/fallout_4/86') "T6a: /api/translations/gamermods/pending detected 2 archives & live siteUrl=$($pendBefore.siteUrl)"

    $applyBody = @{ profileId = $pidKey; language = 'ru' } | ConvertTo-Json -Compress
    $applyRes = Invoke-RestMethod -Uri "$base/api/translations/gamermods/apply" -Method Post -Headers $hdrs -ContentType 'application/json' -Body $applyBody
    Assert-T161 ($applyRes.ok -and $applyRes.extracted -eq 2 -and $applyRes.mounted -ge 2) "T6b: /api/translations/gamermods/apply extracted=$($applyRes.extracted) & mounted=$($applyRes.mounted) VFS layers"

    $f1Ok = Test-Path "$profDir\mods_translations\ru\gm_SimSettlements2_RU\Strings\SS2_ru.STRINGS"
    $f2Ok = Test-Path "$profDir\mods_translations\ru\gm_HudFramework_RU\Interface\Translations\HUDFramework_ru.txt"
    Assert-T161 ($f1Ok -and $f2Ok) "T6c: Both .zip and .7z translation packs unwrapped Data/ cleanly into mods_translations\ru\gm_*"

    $stratumAfter = [IO.File]::ReadAllText($profFile, [Text.UTF8Encoding]::new($false))
    Assert-T161 (($stratumAfter -match 'gm_SimSettlements2_RU') -and ($stratumAfter -match 'gm_HudFramework_RU')) "T6d: Profile .stratum mounts both Gamer-Mods translation layers"

    $pendAfter = Invoke-RestMethod -Uri "$base/api/translations/gamermods/pending?profileId=$pidKey" -Headers $hdrs
    $archivedCnt = (Get-ChildItem "$profDir\translations_dl\_applied" -File -ErrorAction SilentlyContinue).Count
    Assert-T161 ($pendAfter.ok -and $pendAfter.count -eq 0 -and $archivedCnt -eq 2) "T6e: Pending count reset to 0 and 2 applied archives preserved in translations_dl\_applied\"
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
Write-Host ("  v1.6.1 E2E RESULT: {0} PASS / {1} FAIL" -f $script:pass, $script:fail) -ForegroundColor ($(if ($script:fail -eq 0) { 'Green' } else { 'Red' }))
Write-Host "============================================================" -ForegroundColor Cyan
if ($script:fail -gt 0) { exit 1 }
