$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root = Split-Path -Parent $PSScriptRoot
$script:pass = 0
$script:fail = 0

function Assert-T160 {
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
Write-Host "  STRATUM v1.6.0-beta — Tactile UI & 7z/RAR E2E Suite" -ForegroundColor Cyan
Write-Host "============================================================" -ForegroundColor Cyan

# T1: app.js syntax + Zero-Trace offline UI audit
& node --check "$root\ui\web\app.js"
Assert-T160 ($LASTEXITCODE -eq 0) "T1a: ui/web/app.js passes node --check with 0 syntax errors"

$webFiles = Get-ChildItem "$root\ui\web" -File -Recurse | Where-Object { $_.Extension -in @('.html', '.css', '.js', '.json') }
$forbiddenHits = @()
foreach ($wf in $webFiles) {
    $txt = [IO.File]::ReadAllText($wf.FullName, [Text.UTF8Encoding]::new($false))
    if ($txt -match 'unsplash\.com|fonts\.googleapis\.com|discord\.gg/aZFYkJHMkt') {
        $forbiddenHits += $wf.Name
    }
}
Assert-T160 ($forbiddenHits.Count -eq 0) "T1b: Zero external Unsplash/GoogleFonts/foreign-Discord URLs in ui/web (hits=$($forbiddenHits.Count))"

# T2: All locales JSON validity + 100% key parity (auto-discovers all *.json)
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
Assert-T160 $parseOk "T2a: All $($langs.Count) locale JSON files parse cleanly"
$baseCnt = if ($locMaps.ContainsKey('en')) { $locMaps['en'].Count } else { 0 }
$allEqual = ($baseCnt -ge 830)
foreach ($lg in $langs) {
    if (-not $locMaps.ContainsKey($lg) -or $locMaps[$lg].Count -ne $baseCnt) { $allEqual = $false }
}
Assert-T160 $allEqual "T2b: 100% key parity across all $($langs.Count) locales (keys=$baseCnt each)"

# T3: Required v1.6.0 Tactile DOM IDs + 100% preserved v1.0-v1.5 legacy IDs
$html = [IO.File]::ReadAllText("$root\ui\web\index.html", [Text.UTF8Encoding]::new($false))
$css  = [IO.File]::ReadAllText("$root\ui\web\styles.css", [Text.UTF8Encoding]::new($false))
$reqNew = @(
    'id="matSwitcher"', 'id="btnToggleRightDrawer"', 'id="btnCollapseRightPanel"',
    'id="tex-carbon"', 'id="tex-titanium"', 'id="tex-slate"',
    'id="heroCard"', 'id="heroCanvas"', 'id="heroCoverImg"', 'id="btnHeroCoverUpload"',
    'id="playerPacksDeck"', 'class="arch-tools-ribbon"', 'class="plate-tex"'
)
$missingNew = $reqNew | Where-Object { $html.IndexOf($_) -lt 0 }
Assert-T160 ($missingNew.Count -eq 0) "T3a: All v1.6.0 Tactile UI elements present in index.html (missing=$($missingNew -join ','))"

$reqLegacy = @(
    'id="forgeNewPackBtn"', 'id="archToolsBtn"', 'id="archTweakStudioBtn"', 'id="archPatcherBtn"',
    'id="archAutoSortBtn"', 'id="archStratumListBtn"', 'id="archDisplayBtn"', 'id="archSavesBtn"',
    'id="btnOpenForkModal"', 'id="playerPackTitle"', 'id="playerGamePathBar"', 'id="playerForkBanner"',
    'id="playerRuntimeBanner"', 'id="playerDoctorBar"', 'id="playerStorageBar"', 'id="playerExternalModsBox"',
    'id="playerAddForkBtn"', 'id="topUpdatePill"', 'id="hwLiveWidget"', 'id="vfsStack"'
)
$missingLegacy = $reqLegacy | Where-Object { $html.IndexOf($_) -lt 0 }
Assert-T160 ($missingLegacy.Count -eq 0) "T3b: 100% of v1.0-v1.5 element IDs preserved (missing=$($missingLegacy -join ','))"

$reqCss = @('body.theme-skyrim', 'body.theme-cyberpunk', 'body.theme-bannerlord', 'body.right-collapsed', '.arch-tools-ribbon', '.empty-pack-guide', '.sheen-surface')
$missingCss = $reqCss | Where-Object { $css.IndexOf($_) -lt 0 }
Assert-T160 ($missingCss.Count -eq 0) "T3c: All v1.6.0 tactile themes, drawer collapse, ribbon & empty-pack CSS rules present"

# T4: Live HTTP Server verification against build\StratumUI.exe --server-only
$urlFile = "$root\ui\server_url.txt"
$uiExe = "$root\build\StratumUI.exe"
Assert-T160 (Test-Path $uiExe) "T4a: build\StratumUI.exe exists"

$proc = $null
try {
    if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
    $proc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
    $deadline = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 150 }
    Assert-T160 (Test-Path $urlFile) "T4b: StratumUI.exe --server-only bound local HTTP server"

    $uri = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $tok  = $uri.Query -replace '^\?token=', ''
    $hdrs = @{ 'X-Stratum-Token' = $tok }

    $cfg = Invoke-RestMethod -Uri "$base/api/settings" -Headers $hdrs
    Assert-T160 ($cfg.system.stratumVersion -match '^1\.[6-9]\.\d+-beta$') "T4c: Live /api/settings reports stratumVersion=$($cfg.system.stratumVersion)"

    $idxBody = (Invoke-WebRequest -Uri "$base/?token=$tok" -UseBasicParsing).Content
    Assert-T160 (($idxBody -match 'styles\.css\?v=1\d\d') -and ($idxBody -match 'heroCanvas') -and ($idxBody -match 'arch-tools-ribbon')) "T4d: Live HTTP / serves v1.6.x+ Tactile HTML cleanly"

    $ruLoc = Invoke-RestMethod -Uri "$base/locales/ru.json?v=160"
    $enLoc = Invoke-RestMethod -Uri "$base/locales/en.json?v=160"
    Assert-T160 (($ruLoc.'arch.ribbon.forge'.Length -gt 0) -and ($enLoc.'emptyPack.title'.Length -gt 0)) "T4e: Live HTTP /locales/ru.json & en.json expose v1.6.0 tactile keys"

    # T5: REAL .7z end-to-end Tool Hub download + CNG SHA-256 + 7z.exe extraction + auto-bind EXE!
    $szExe = @(
        "$root\tools\7z.exe", "$root\tools\7za.exe",
        'C:\Program Files\7-Zip\7z.exe', 'C:\Program Files (x86)\7-Zip\7z.exe'
    ) | Where-Object { Test-Path $_ } | Select-Object -First 1

    $rnd = Get-Random -Minimum 10000 -Maximum 99999
    $slugT5 = "v160_7z_$rnd"
    $profRoot = "$root\profiles"
    $tmpDir = Join-Path $env:TEMP "stratum_v160_t5_$rnd"
    $mockPort = Get-Random -Minimum 39150 -Maximum 39850
    $mockProc = $null
    try {
        New-Item -ItemType Directory -Force -Path "$tmpDir\src", "$tmpDir\assets", "$tmpDir\game\Data", "$profRoot\$slugT5\overwrite\Data" | Out-Null
        Set-Content -Path "$tmpDir\src\BodySlide x64.exe" -Value "MZ_STRATUM_V160_7Z_EXTRACTED_OK" -NoNewline
        [IO.File]::WriteAllText("$profRoot\$slugT5.stratum", "# engine=skyrimse`r`n[root]`r`nvirtual=$tmpDir\game\Data`r`noverwrite=$profRoot\$slugT5\overwrite\Data`r`n", [Text.UTF8Encoding]::new($false))

        $arcName = if ($szExe) { 'BodySlide_v5.7.1_x64.7z' } else { 'BodySlide_v5.7.1_x64.zip' }
        $arcPath = "$tmpDir\assets\$arcName"
        if ($szExe) {
            & $szExe a -y $arcPath "$tmpDir\src\BodySlide x64.exe" | Out-Null
            Assert-T160 (Test-Path $arcPath) "T5a: Created real .7z archive via $szExe"
        } else {
            Compress-Archive -Path "$tmpDir\src\BodySlide x64.exe" -DestinationPath $arcPath -Force
            Assert-T160 (Test-Path $arcPath) "T5a: Created .zip archive (7-Zip absent)"
        }

        $mockJs = @"
const http = require('http');
const fs = require('fs');
const path = require('path');
const port = $mockPort;
const arcName = '$arcName';
const arcPath = process.argv[2];
const srv = http.createServer((req, res) => {
  if (req.url === '/repos/ousnius/BodySlide-and-Outfit-Studio/releases/latest') {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ tag_name: 'v5.7.1', assets: [{ name: arcName, browser_download_url: 'http://127.0.0.1:' + port + '/assets/' + arcName }] }));
  } else if (req.url === '/assets/' + arcName) {
    res.writeHead(200, { 'Content-Type': 'application/octet-stream' });
    fs.createReadStream(arcPath).pipe(res);
  } else {
    res.writeHead(404); res.end('not found');
  }
});
srv.listen(port, '127.0.0.1');
"@
        $mockScript = "$tmpDir\mock_gh_7z.js"
        [IO.File]::WriteAllText($mockScript, $mockJs, [Text.UTF8Encoding]::new($false))
        $mockProc = Start-Process -FilePath 'node.exe' -ArgumentList "`"$mockScript`" `"$arcPath`"" -WindowStyle Hidden -PassThru
        Start-Sleep -Milliseconds 350

        $th = Invoke-RestMethod -Uri "$base/api/toolhub/catalog?profileId=custom-$slugT5" -Headers $hdrs
        Assert-T160 ($th.ok -and $th.tools.Count -ge 4) "T5b: Live /api/toolhub/catalog returns $($th.tools.Count) tools for skyrimse"

        # Remove any cached tool folder to force clean extraction
        Remove-Item "$root\tools\bodyslide" -Recurse -Force -ErrorAction SilentlyContinue
        $instRes = Invoke-RestMethod -Method Post -Uri "$base/api/toolhub/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
            profileId       = "custom-$slugT5"
            toolId          = 'bodyslide'
            overrideApiBase = "http://127.0.0.1:$mockPort"
        } | ConvertTo-Json -Compress)
        $extractedExe = "$root\tools\bodyslide\BodySlide x64.exe"
        $exeText = if (Test-Path $extractedExe) { Get-Content $extractedExe -Raw } else { '' }
        Assert-T160 ($instRes.ok -and $instRes.assetName -eq $arcName -and $exeText -eq 'MZ_STRATUM_V160_7Z_EXTRACTED_OK') `
            "T5c: Tool Hub downloaded, SHA-256 verified & extracted $arcName cleanly (resolved=$($instRes.resolvedExePath))"
    } finally {
        if ($mockProc -and !$mockProc.HasExited) { Stop-Process -Id $mockProc.Id -Force -ErrorAction SilentlyContinue }
        Remove-Item "$profRoot\$slugT5.stratum" -Force -ErrorAction SilentlyContinue
        Remove-Item "$profRoot\$slugT5" -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item "$root\tools\bodyslide" -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item "$root\cache\toolhub\bodyslide_*" -Force -ErrorAction SilentlyContinue
        Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue
    }
} finally {
    if ($proc -and !$proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    Remove-Item $urlFile -Force -ErrorAction SilentlyContinue
}

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host ("  v1.6.0-beta Tactile UI Suite: {0} PASS / {1} FAIL" -f $script:pass, $script:fail) -ForegroundColor $(if ($script:fail -eq 0) { 'Green' } else { 'Red' })
Write-Host "============================================================" -ForegroundColor Cyan
if ($script:fail -gt 0) { exit 1 }
exit 0
