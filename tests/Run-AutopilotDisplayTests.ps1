$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

Write-Host '=== STRATUM Collection Autopilot + BSDIFF40 + Display Settings E2E Suite ===' -ForegroundColor Cyan

$root    = 'D:\StratumWorkspace'
$urlFile = "$root\ui\server_url.txt"
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }

$p = Start-Process -FilePath "$root\build\StratumUI.exe" -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
$passed = 0
$failed = 0
function Assert-Test {
    param([string]$Name, [bool]$Cond, [string]$Detail = '')
    if ($Cond) {
        Write-Host "  [PASS] $Name $Detail" -ForegroundColor Green
        $script:passed++
    } else {
        Write-Host "  [FAIL] $Name $Detail" -ForegroundColor Red
        $script:failed++
    }
}

try {
    $dl = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile)) { throw 'StratumUI --server-only failed to bind' }
    $uri  = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdr  = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

    # AD1: Run PURE C++ Collection Autopilot on real A StoryWealth rev 287 profile!
    $swBody = @{ profileId = 'custom-nexus_fallout4_5atq9t' } | ConvertTo-Json
    $ar = Invoke-RestMethod -Method Post -Uri "$base/api/nexus/collection/apply-manifest" -Headers $hdr -Body $swBody -ContentType 'application/json'
    Write-Host ("  Autopilot result: fomod={0}/{1} ({2} files), bsdiff40={3} ok / {4} fail, modRules={5}, rootLayers={6}, dataLayers={7}, plugins={8} (full={9}, esl={10}, dropped={11})" -f `
        $ar.fomodApplied, $ar.fomodTotal, $ar.fomodFilesCopied, $ar.patchesApplied, $ar.patchesFailed, `
        $ar.modRulesResolved, $ar.rootLayersMounted, $ar.dataLayersTotal, $ar.pluginsEnabled, `
        $ar.pluginsFullSlots, $ar.pluginsEslSlots, $ar.pluginsDroppedMissingMaster) -ForegroundColor Cyan

    Assert-Test 'AD1a: C++ Autopilot parsed real StoryWealth collection.json' ($ar.ok -and $ar.manifestFound)
    Assert-Test 'AD1b: C++ FOMOD replay materialized >= 74/77 FOMODs' ($ar.fomodApplied -ge 74 -and $ar.fomodFilesCopied -ge 5000) "($($ar.fomodApplied)/$($ar.fomodTotal), $($ar.fomodFilesCopied) files)"
    Assert-Test 'AD1c: Pure C++ BZip2+BSDIFF40 patched real StoryWealth .diff files' ($ar.patchesApplied -ge 20 -and $ar.patchesFailed -eq 0) "(applied=$($ar.patchesApplied), failed=$($ar.patchesFailed))"
    Assert-Test 'AD1d: C++ modRules topological sort + root DLL separation + verified plugins.txt' ($ar.modRulesResolved -ge 150 -and $ar.rootLayersMounted -ge 1 -and $ar.pluginsEnabled -ge 700 -and $ar.pluginsDroppedMissingMaster -eq 0)

    # AD2: Verify pure C++ BSDIFF40 patched .esp files have valid TES4 magic header!
    $patchOverlay = "$root\profiles\nexus_fallout4_5atq9t\mods_patches\CollectionPatches"
    $patchedEsps = Get-ChildItem $patchOverlay -Recurse -File | Where-Object { $_.Extension -match '^\.(esp|esl|esm)$' }
    $validTes4 = 0
    foreach ($pe in $patchedEsps) {
        $b = [System.IO.File]::ReadAllBytes($pe.FullName)
        if ($b.Length -ge 24 -and [System.Text.Encoding]::ASCII.GetString($b, 0, 4) -eq 'TES4') { $validTes4++ }
    }
    Assert-Test 'AD2: All BSDIFF40 patched .esp/.esl files have valid TES4 binary headers' ($patchedEsps.Count -ge 30 -and $validTes4 -eq $patchedEsps.Count) "($validTes4/$($patchedEsps.Count) valid TES4)"

    # AD3: Verify plugins.txt contains TransferSettlements.esp + Rusty Face Fix.esp & .stratum priority order!
    $ptRaw = Get-Content "$root\profiles\nexus_fallout4_5atq9t\profile\AppData\plugins.txt" -Raw
    $stLines = Get-Content "$root\profiles\nexus_fallout4_5atq9t.stratum"
    $posPatch = ($stLines | Select-String 'CollectionPatches' | Select-Object -First 1).LineNumber
    $posExo   = ($stLines | Select-String 'mods\\eXofied Goodneighbor$' | Select-Object -First 1).LineNumber
    $posBg    = ($stLines | Select-String 'mods\\Better Goodneighbor$' | Select-Object -First 1).LineNumber
    $posF4se  = ($stLines | Select-String 'A StoryWealth - F4SE Settings' | Select-Object -First 1).LineNumber
    $posBuf   = ($stLines | Select-String 'mods\\Buffout 4$' | Select-Object -First 1).LineNumber
    Assert-Test 'AD3: plugins.txt & VFS priority order verified' `
        ($ptRaw -match '\*TransferSettlements\.esp' -and $ptRaw -match '\*Rusty Face Fix\.esp' -and $posPatch -gt 0 -and $posExo -lt $posBg -and $posF4se -lt $posBuf) `
        "(patch@$posPatch, eXo@$posExo<BG@$posBg, F4SE_Set@$posF4se<Buffout@$posBuf)"

    # AD4: GET /api/profile/display reads native monitor resolution & current profile INI
    $disp = Invoke-RestMethod -Uri "$base/api/profile/display?profile=custom-nexus_fallout4_5atq9t" -Headers $hdr
    Assert-Test 'AD4: GET /api/profile/display returns native resolution & isolated INI' `
        ($disp.ok -and $disp.nativeWidth -ge 640 -and $disp.nativeHeight -ge 480 -and $disp.looseFilesEnabled) `
        "(cur=$($disp.width)x$($disp.height) $($disp.mode), native=$($disp.nativeWidth)x$($disp.nativeHeight))"

    # AD5: Create fresh test profile -> verify automatic native Prefs.ini + Custom.ini + POST /api/profile/display round-trip!
    $tmpSlug = 'test_disp_autopilot_e2e'
    $tmpProfDir = "$root\profiles\$tmpSlug"
    $tmpStrat   = "$root\profiles\$tmpSlug.stratum"
    if (Test-Path $tmpProfDir) { Remove-Item $tmpProfDir -Recurse -Force }
    if (Test-Path $tmpStrat)   { Remove-Item $tmpStrat -Force }

    try {
        $cpBody = @{ engineId = 'fallout4'; profileName = $tmpSlug; gameDir = 'D:\SteamLibrary\steamapps\common\Fallout 4' } | ConvertTo-Json
        $cp = Invoke-RestMethod -Method Post -Uri "$base/api/engines/create-profile" -Headers $hdr -Body $cpBody -ContentType 'application/json'
        $seededPrefs  = Test-Path "$tmpProfDir\profile\Documents\Fallout4Prefs.ini"
        $seededCustom = Test-Path "$tmpProfDir\profile\Documents\Fallout4Custom.ini"
        $custTxt      = if ($seededCustom) { Get-Content "$tmpProfDir\profile\Documents\Fallout4Custom.ini" -Raw } else { '' }
        Assert-Test 'AD5a: New Bethesda profile auto-seeds native Prefs.ini + Archive Invalidation Custom.ini' `
            ($cp.ok -and $seededPrefs -and $seededCustom -and $custTxt -match 'bInvalidateOlderFiles=1')

        $updBody = @{
            profileId = "custom-$tmpSlug"
            width = 2560; height = 1440; mode = 'borderless'; preset = 'ultra'; fov = 90; vsync = $false; looseFilesEnabled = $true
        } | ConvertTo-Json
        $wr = Invoke-RestMethod -Method Post -Uri "$base/api/profile/display" -Headers $hdr -Body $updBody -ContentType 'application/json'
        $rd = Invoke-RestMethod -Uri "$base/api/profile/display?profile=custom-$tmpSlug" -Headers $hdr
        Assert-Test 'AD5b: POST/GET /api/profile/display persists 2560x1440 ultra FOV=90 VSync=false cleanly' `
            ($wr.ok -and $rd.width -eq 2560 -and $rd.height -eq 1440 -and $rd.mode -eq 'borderless' -and $rd.preset -eq 'ultra' -and $rd.fov -eq 90 -and $rd.vsync -eq $false)
    } finally {
        if (Test-Path $tmpProfDir) { Remove-Item $tmpProfDir -Recurse -Force -ErrorAction SilentlyContinue }
        if (Test-Path $tmpStrat)   { Remove-Item $tmpStrat -Force -ErrorAction SilentlyContinue }
    }
} finally {
    if ($p -and !$p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}

Write-Host "=== RESULT: $passed PASS, $failed FAIL ===" -ForegroundColor $(if ($failed -eq 0) { 'Green' } else { 'Red' })
if ($failed -gt 0) { exit 1 }
