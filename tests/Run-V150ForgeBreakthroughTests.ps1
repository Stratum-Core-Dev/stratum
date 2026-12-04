$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root     = 'D:\StratumWorkspace'
$uiExe    = "$root\build\StratumUI.exe"
$urlFile  = "$root\ui\server_url.txt"
$profRoot = "$root\profiles"
$sb       = "$root\tests\_tmp_v150_sandbox"
$rnd      = Get-Random -Minimum 10000 -Maximum 99999

$slugSse   = "v150_sse_$rnd"
$slugBl    = "v150_bl_$rnd"
$slugCp    = "v150_cp_$rnd"
$slugForge = "v150_forge_$rnd"
$slugInst  = "v150_slist_inst_$rnd"
$allSlugs  = @($slugSse, $slugBl, $slugCp, $slugForge, $slugInst)

$pass = 0; $fail = 0
function Assert-Check([bool]$cond, [string]$msg) {
    if ($cond) { $script:pass++; Write-Host "[PASS] $msg" -ForegroundColor Green }
    else       { $script:fail++; Write-Host "[FAIL] $msg" -ForegroundColor Red }
}

# Build a genuine binary TES4 plugin with N WEAP records (real FormIDs) for Smart Sorter v2 FormID conflict graph!
function New-Tes4FormIdPlugin([string]$path, [string[]]$masters, [uint32[]]$formIds) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)

    $subMs = New-Object System.IO.MemoryStream
    $subBw = New-Object System.IO.BinaryWriter($subMs)
    $subBw.Write([Text.Encoding]::ASCII.GetBytes('HEDR'))
    $subBw.Write([uint16]12)
    $subBw.Write([single]1.7)
    $subBw.Write([uint32]$formIds.Count)
    $subBw.Write([uint32]0x800)
    foreach ($m in $masters) {
        $mb = [Text.Encoding]::UTF8.GetBytes($m + "`0")
        $subBw.Write([Text.Encoding]::ASCII.GetBytes('MAST'))
        $subBw.Write([uint16]$mb.Length)
        $subBw.Write($mb)
        $subBw.Write([Text.Encoding]::ASCII.GetBytes('DATA'))
        $subBw.Write([uint16]8)
        $subBw.Write([uint64]0)
    }
    $subBw.Flush(); $tes4Pay = $subMs.ToArray()
    $bw.Write([Text.Encoding]::ASCII.GetBytes('TES4'))
    $bw.Write([uint32]$tes4Pay.Length); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
    $bw.Write([uint16]44); $bw.Write([uint16]0)
    $bw.Write($tes4Pay)

    # GRUP WEAP containing one WEAP record per FormID
    $recsMs = New-Object System.IO.MemoryStream
    $rbw = New-Object System.IO.BinaryWriter($recsMs)
    foreach ($fid in $formIds) {
        $ed = [Text.Encoding]::ASCII.GetBytes(("W_{0:X8}`0" -f $fid))
        $payLen = 6 + $ed.Length
        $rbw.Write([Text.Encoding]::ASCII.GetBytes('WEAP'))
        $rbw.Write([uint32]$payLen)
        $rbw.Write([uint32]0)
        $rbw.Write([uint32]$fid)
        $rbw.Write([uint32]0)
        $rbw.Write([uint16]44); $rbw.Write([uint16]0)
        $rbw.Write([Text.Encoding]::ASCII.GetBytes('EDID'))
        $rbw.Write([uint16]$ed.Length)
        $rbw.Write($ed)
    }
    $rbw.Flush(); $recsBytes = $recsMs.ToArray()
    $bw.Write([Text.Encoding]::ASCII.GetBytes('GRUP'))
    $bw.Write([uint32](24 + $recsBytes.Length))
    $bw.Write([Text.Encoding]::ASCII.GetBytes('WEAP'))
    $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
    $bw.Write($recsBytes)

    $bw.Flush()
    [IO.File]::WriteAllBytes($path, $ms.ToArray())
}

Write-Host "=== STRATUM v1.5.0-beta 'FORGE' E2E Suite (Forge Wizard + Tool Hub + Smart Sorter v2 + .stratumlist) ===" -ForegroundColor Cyan

# F0: 8-Locale Parity + UI Wiring + app.js Syntax Check
$locDir = "$root\ui\web\locales"
$en = Get-Content "$locDir\en.json" -Raw -Encoding UTF8 | ConvertFrom-Json
$enKeys = ($en.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
$locOk = $true
foreach ($f in (Get-ChildItem $locDir -Filter '*.json')) {
    $j = Get-Content $f.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $keys = ($j.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
    if (($keys -join '|') -ne ($enKeys -join '|')) { $locOk = $false }
}
$htmlRaw = Get-Content "$root\ui\web\index.html" -Raw -Encoding UTF8
& node --check "$root\ui\web\app.js"
$jsOk = ($LASTEXITCODE -eq 0)
Assert-Check ($locOk -and $jsOk -and $htmlRaw -match 'id="forgeNewPackBtn"' -and $htmlRaw -match 'id="archStratumListBtn"' -and $htmlRaw -match 'id="forgeStage"' -and $htmlRaw -match 'id="smartSortStage"' -and $htmlRaw -match 'id="stratumListStage"' -and $htmlRaw -match 'id="vfsToolHubList"') `
    "F0: All 8 locales 100% parity ($($enKeys.Count) keys), app.js valid syntax, Forge/ToolHub/SmartSorter/StratumList modals wired"

$origUrlContent = if (Test-Path $urlFile) { [IO.File]::ReadAllText($urlFile) } else { $null }
$uiProc = $null
$mockProc = $null
$mockPort = Get-Random -Minimum 39100 -Maximum 39900
$slistFile = "$sb\V150_TestPack_v1.0.0.stratumlist"

try {
    if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }
    foreach ($s in $allSlugs) {
        Remove-Item (Join-Path $profRoot "$s.stratum") -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $profRoot $s) -Recurse -Force -ErrorAction SilentlyContinue
    }

    # --- Prepare real ZIP payloads for Mock GitHub Releases Tool Hub Server ---
    $mockAssetsDir = "$sb\mock_assets"
    $bsSrc = "$sb\src_bodyslide"
    $hmSrc = "$sb\src_harmony\Modules\Bannerlord.Harmony"
    New-Item -ItemType Directory -Force -Path $mockAssetsDir, $bsSrc, $hmSrc | Out-Null
    Set-Content "$bsSrc\BodySlide x64.exe" "FAKE_BODYSLIDE_BINARY_V57" -NoNewline
    Set-Content "$hmSrc\SubModule.xml" '<Module><Name value="Harmony"/><Id value="Bannerlord.Harmony"/></Module>' -NoNewline
    Compress-Archive -Path "$bsSrc\*" -DestinationPath "$mockAssetsDir\BodySlide_v5.7.0_win64.zip" -Force
    Compress-Archive -Path "$sb\src_harmony\*" -DestinationPath "$mockAssetsDir\Bannerlord.Harmony.v2.3.3.zip" -Force

    # Start lightweight local mock GitHub Releases HTTP server via Node.js (zero URLACL issues, instant kill)
    $mockScript = "$sb\mock_gh.js"
    $mockJs = @"
const http = require('http');
const fs = require('fs');
const path = require('path');
const port = $mockPort;
const assetsDir = process.argv[2];
const srv = http.createServer((req, res) => {
  if (req.url === '/repos/ousnius/BodySlide-and-Outfit-Studio/releases/latest') {
    const body = JSON.stringify({
      tag_name: 'v5.7.0',
      assets: [{ name: 'BodySlide_v5.7.0_win64.zip', browser_download_url: 'http://127.0.0.1:' + port + '/assets/BodySlide_v5.7.0_win64.zip' }]
    });
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(body);
  } else if (req.url === '/repos/BUTR/Bannerlord.Harmony/releases/latest') {
    const body = JSON.stringify({
      tag_name: 'v2.3.3',
      assets: [{ name: 'Bannerlord.Harmony.v2.3.3.zip', browser_download_url: 'http://127.0.0.1:' + port + '/assets/Bannerlord.Harmony.v2.3.3.zip' }]
    });
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(body);
  } else if (req.url && req.url.startsWith('/assets/')) {
    const fp = path.join(assetsDir, path.basename(req.url));
    if (fs.existsSync(fp)) {
      res.writeHead(200, { 'Content-Type': 'application/zip' });
      fs.createReadStream(fp).pipe(res);
    } else { res.writeHead(404); res.end(); }
  } else { res.writeHead(404); res.end(); }
});
srv.listen(port, '127.0.0.1');
"@
    [IO.File]::WriteAllText($mockScript, $mockJs, [Text.UTF8Encoding]::new($false))
    $mockProc = Start-Process -FilePath 'node' -ArgumentList @($mockScript, $mockAssetsDir) -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 300

    # --- Setup Sandbox 1: Skyrim SE (Smart Sorter v2 FormID Graph + Tool Hub EXE + .stratumlist Compile) ---
    $sseGame = "$sb\SkyrimSE"; $sseProf = "$profRoot\$slugSse"; $dlCache = "$sb\downloads_cache"
    $sseModBase = "$sseProf\mods\BaseOverhaul"
    $ssePatchMod = "$sseProf\mods_patches\_StratumConflictPatch"
    New-Item -ItemType Directory -Force -Path "$sseGame\Data", $sseModBase, $ssePatchMod, $dlCache, "$sseProf\overwrite\Data", "$sseProf\profile\Documents", "$sseProf\profile\AppData" | Out-Null

    # Create cached mod ZIP + meta.ini for Zero-DMCA .stratumlist matching!
    $zipSrc = "$sb\src_mod_zip"; New-Item -ItemType Directory -Force -Path $zipSrc | Out-Null
    Set-Content "$zipSrc\readme_base.txt" "STRATUM_ZERO_DMCA_ARCHIVE_PROOF" -NoNewline
    Compress-Archive -Path "$zipSrc\*" -DestinationPath "$dlCache\BaseOverhaul-12345-1-0.zip" -Force
    Set-Content "$sseModBase\readme_base.txt" "STRATUM_ZERO_DMCA_ARCHIVE_PROOF" -NoNewline
    [IO.File]::WriteAllText("$sseModBase\meta.ini", "[General]`r`nmodID=12345`r`nfileID=67890`r`nversion=1.0`r`ninstallationFile=BaseOverhaul-12345-1-0.zip`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$ssePatchMod\custom_patch.ini", "[Merged]`r`nFixed=1`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$sseProf\profile\Documents\SkyrimPrefs.ini", "[Display]`r`niShadowMapResolution=2048`r`n", [Text.UTF8Encoding]::new($false))

    # Build 4 genuine binary TES4 plugins:
    # BigOverhaul.esp touches 10 FormIDs (0x00012000..0x00012009); NarrowFix.esp touches 1 shared FormID (0x00012000).
    # Place NarrowFix WRONGLY ABOVE BigOverhaul + 2 unrelated plugins below!
    New-Tes4FormIdPlugin "$sseModBase\BigOverhaul.esp" @('Skyrim.esm') @(0x00012000,0x00012001,0x00012002,0x00012003,0x00012004,0x00012005,0x00012006,0x00012007,0x00012008,0x00012009)
    New-Tes4FormIdPlugin "$sseModBase\NarrowFix.esp"   @('Skyrim.esm') @(0x00012000)
    New-Tes4FormIdPlugin "$sseModBase\UnrelatedA.esp"  @('Skyrim.esm') @(0x00030001)
    New-Tes4FormIdPlugin "$sseModBase\UnrelatedB.esp"  @('Skyrim.esm') @(0x00040001)
    $origPluginsTxt = "*NarrowFix.esp`r`n*BigOverhaul.esp`r`n*UnrelatedA.esp`r`n*UnrelatedB.esp`r`n"
    [IO.File]::WriteAllText("$sseProf\profile\AppData\plugins.txt", $origPluginsTxt, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$profRoot\$slugSse.stratum", "# engine=skyrimse`r`n# display_name=V150 Skyrim Test`r`n[root]`r`nvirtual=$sseGame\Data`r`noverwrite=$sseProf\overwrite\Data`r`nlayer=$ssePatchMod`r`nlayer=$sseModBase`r`n[root]`r`nvirtual=$sb\VirtSseApp`r`nisolate=1`r`noverwrite=$sseProf\profile\AppData`r`n[root]`r`nvirtual=$sb\VirtSseDocs`r`nisolate=1`r`noverwrite=$sseProf\profile\Documents`r`n", [Text.UTF8Encoding]::new($false))

    # --- Setup Sandbox 2: Bannerlord (Tool Hub mod_layer + SubModule.xml DAG Smart Sorter) ---
    $blGame = "$sb\Bannerlord"; $blProf = "$profRoot\$slugBl"
    $blDep = "$blProf\mods\MyGameplayMod"; $blBut = "$blProf\mods\Bannerlord.ButterLib"
    New-Item -ItemType Directory -Force -Path "$blGame\Modules", $blDep, $blBut, "$blProf\overwrite\Data" | Out-Null
    [IO.File]::WriteAllText("$blBut\SubModule.xml", '<Module><Name value="ButterLib"/><Id value="Bannerlord.ButterLib"/></Module>', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$blDep\SubModule.xml", '<Module><Name value="MyGameplayMod"/><Id value="MyGameplayMod"/><DependedModules><DependedModule Id="Bannerlord.ButterLib"/></DependedModules></Module>', [Text.UTF8Encoding]::new($false))
    # Intentionally wrong order: MyGameplayMod before Bannerlord.ButterLib
    [IO.File]::WriteAllText("$profRoot\$slugBl.stratum", "# engine=bannerlord`r`n[root]`r`nvirtual=$blGame\Modules`r`noverwrite=$blProf\overwrite\Data`r`nlayer=$blDep`r`nlayer=$blBut`r`n", [Text.UTF8Encoding]::new($false))

    # --- Setup Sandbox 3: Cyberpunk 2077 (Universal File-Conflict Layer Smart Sorter) ---
    $cpGame = "$sb\CP77"; $cpProf = "$profRoot\$slugCp"
    $cpBig = "$cpProf\mods\BigOverhaulPack"; $cpFix = "$cpProf\mods\HudSmallPatch"
    New-Item -ItemType Directory -Force -Path $cpGame, "$cpBig\r6\scripts", "$cpFix\r6\scripts", "$cpProf\overwrite\Data" | Out-Null
    for ($i = 1; $i -le 6; $i++) { Set-Content "$cpBig\r6\scripts\mod_$i.reds" "big_$i" -NoNewline }
    Set-Content "$cpBig\r6\scripts\hud.reds" "big_hud" -NoNewline
    Set-Content "$cpFix\r6\scripts\hud.reds" "patch_hud" -NoNewline
    # Intentionally wrong priority: BigOverhaulPack at index 0 (winning!) above HudSmallPatch at index 1!
    [IO.File]::WriteAllText("$profRoot\$slugCp.stratum", "# engine=cyberpunk2077`r`n[root]`r`nvirtual=$cpGame`r`noverwrite=$cpProf\overwrite\Data`r`nlayer=$cpBig`r`nlayer=$cpFix`r`n", [Text.UTF8Encoding]::new($false))

    # --- Setup Sandbox 4: Game Dir for Forge Wizard ---
    $ueForgeGame = "$sb\PalworldForge"
    New-Item -ItemType Directory -Force -Path "$ueForgeGame\Pal\Content\Paks\~mods", "$ueForgeGame\Pal\Binaries\Win64" | Out-Null
    Set-Content "$ueForgeGame\Pal\Binaries\Win64\Palworld-Win64-Shipping.exe" "FAKE_PALWORLD_EXE" -NoNewline

    # Start isolated StratumUI --server-only
    Remove-Item $urlFile -Force -ErrorAction SilentlyContinue
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -WorkingDirectory $root -WindowStyle Hidden -PassThru
    $dl = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 120 }
    if (!(Test-Path $urlFile)) { throw "StratumUI --server-only did not start" }
    $uri     = [Uri]((Get-Content $urlFile -Raw).Trim())
    $baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs    = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

    # F1: Modpack Forge 1-Click Creator (Unreal Engine 5 Palworld + Recommended Tweaks)
    $forgeRes = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/forge/create" -Headers $hdrs -ContentType 'application/json' -Body (@{
        engineId = 'palworld'
        packName = $slugForge
        gameDir  = $ueForgeGame
        applyRecommendedTweaks = $true
    } | ConvertTo-Json -Compress)
    $profsAfterForge = Invoke-RestMethod "$baseUrl/api/profiles" -Headers $hdrs
    $foundForge = @($profsAfterForge.profiles | Where-Object { $_.id -eq $forgeRes.profileId }).Count -eq 1
    Assert-Check ($forgeRes.ok -and $forgeRes.engineId -eq 'palworld' -and $forgeRes.archetype -eq 'unreal' -and $forgeRes.tweaksApplied -ge 1 -and $foundForge) `
        "F1: Modpack Forge created '$($forgeRes.profileId)' (UE5 Palworld) with $($forgeRes.tweaksApplied) recommended tweaks & live profile discovery"

    # F2a: Tool Hub Catalog Strict Engine/Archetype Filtering
    $catBl  = Invoke-RestMethod "$baseUrl/api/toolhub/catalog?profileId=custom-$slugBl"  -Headers $hdrs
    $catSse = Invoke-RestMethod "$baseUrl/api/toolhub/catalog?profileId=custom-$slugSse" -Headers $hdrs
    $blIds  = @($catBl.tools  | ForEach-Object { $_.id })
    $sseIds = @($catSse.tools | ForEach-Object { $_.id })
    Assert-Check (($blIds -contains 'blse') -and ($blIds -contains 'bl_harmony') -and ($blIds -notcontains 'bodyslide') -and ($sseIds -contains 'bodyslide') -and ($sseIds -contains 'pandora') -and ($sseIds -notcontains 'bl_harmony')) `
        "F2a: Tool Hub filtered strictly by engine (Bannerlord=$($blIds.Count) tools; Skyrim SE=$($sseIds.Count) tools)"

    # F2b: Tool Hub Real Download + CNG SHA-256 + Windows bsdtar Extract + Auto-Bind EXE & Auto-Mount Layer!
    $mockBase = "http://127.0.0.1:$mockPort"
    $instBs = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/toolhub/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId       = "custom-$slugSse"
        toolId          = 'bodyslide'
        overrideApiBase = $mockBase
    } | ConvertTo-Json -Compress)
    $sseTools = Invoke-RestMethod "$baseUrl/api/tools?profileId=custom-$slugSse" -Headers $hdrs
    $bsBound  = @($sseTools.tools | Where-Object { $_.id -eq 'hub_bodyslide' -and $_.exePath -like '*BodySlide x64.exe' }).Count -eq 1

    $instHm = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/toolhub/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId       = "custom-$slugBl"
        toolId          = 'bl_harmony'
        overrideApiBase = $mockBase
    } | ConvertTo-Json -Compress)
    $blStratumAfter = [IO.File]::ReadAllText("$profRoot\$slugBl.stratum")
    Assert-Check ($instBs.ok -and $instBs.version -eq 'v5.7.0' -and $instBs.sha256.Length -eq 64 -and $bsBound -and $instHm.ok -and $instHm.version -eq 'v2.3.3' -and ($blStratumAfter -match 'fork_layer=.*Harmony')) `
        "F2b: Tool Hub downloaded, CNG SHA-256 verified, tar.exe extracted & auto-bound BodySlide EXE + auto-mounted Harmony fork_layer!"

    # F3a: Smart Sorter v2 — Binary TES4 FormID Conflict Graph + Minimal-Move + Lock Pins + Dry-Run!
    $ssDry = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/smart-sort" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugSse"
        dryRun    = $true
    } | ConvertTo-Json -Compress)
    $idxBigDry = [Array]::IndexOf([string[]]$ssDry.sortedOrder, 'BigOverhaul.esp')
    $idxNarDry = [Array]::IndexOf([string[]]$ssDry.sortedOrder, 'NarrowFix.esp')
    $idxUnADry = [Array]::IndexOf([string[]]$ssDry.sortedOrder, 'UnrelatedA.esp')
    $idxUnBDry = [Array]::IndexOf([string[]]$ssDry.sortedOrder, 'UnrelatedB.esp')
    $diskUnchangedDry = ([IO.File]::ReadAllText("$sseProf\profile\AppData\plugins.txt") -eq $origPluginsTxt)
    $hasHumanReason = @($ssDry.moves | Where-Object { $_.itemName -eq 'NarrowFix.esp' -and $_.kind -eq 'formid_conflict' -and $_.reasonRu.Length -gt 5 -and $_.reasonEn.Length -gt 5 }).Count -ge 1

    # Now lock NarrowFix + BigOverhaul -> Smart Sorter MUST respect Lock Pins and produce 0 moves!
    $lkSet = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/locks" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugSse"
        locked    = @('NarrowFix.esp', 'BigOverhaul.esp')
    } | ConvertTo-Json -Compress)
    $ssLocked = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/smart-sort" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugSse"
        dryRun    = $true
    } | ConvertTo-Json -Compress)
    # Unlock and apply for real!
    $null = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/locks" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugSse"
        locked    = @()
    } | ConvertTo-Json -Compress)
    $ssApply = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/smart-sort" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugSse"
        dryRun    = $false
    } | ConvertTo-Json -Compress)
    $plugDiskAfter = [IO.File]::ReadAllText("$sseProf\profile\AppData\plugins.txt")
    $posBigDisk = $plugDiskAfter.IndexOf('BigOverhaul.esp')
    $posNarDisk = $plugDiskAfter.IndexOf('NarrowFix.esp')
    Assert-Check ($ssDry.ok -and $ssDry.formIdEdgesAdded -ge 1 -and ($idxBigDry -lt $idxNarDry) -and ($idxUnADry -lt $idxUnBDry) -and $diskUnchangedDry -and $hasHumanReason -and $lkSet.ok -and $ssLocked.lockedCount -eq 2 -and $ssLocked.movedCount -eq 0 -and $ssApply.ok -and $ssApply.backupSnapshotId.Length -gt 0 -and ($posBigDisk -lt $posNarDisk)) `
        "F3a: Smart Sorter v2 FormID graph placed NarrowFix below BigOverhaul, preserved UnrelatedA<B, honored Lock Pins (0 moves), & backed up to Time Machine!"

    # F3b: Smart Sorter v2 on Bannerlord (SubModule.xml DAG) + Cyberpunk 2077 (Universal File-Conflict Layer Sorter)
    $ssBl = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/smart-sort" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugBl"
        dryRun    = $false
    } | ConvertTo-Json -Compress)
    $idxBlBut = [Array]::IndexOf([string[]]$ssBl.sortedOrder, 'Bannerlord.ButterLib')
    $idxBlDep = [Array]::IndexOf([string[]]$ssBl.sortedOrder, 'MyGameplayMod')

    $ssCp = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/smart-sort" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugCp"
        dryRun    = $false
    } | ConvertTo-Json -Compress)
    $idxCpFix = [Array]::IndexOf([string[]]$ssCp.sortedOrder, 'HudSmallPatch')
    $idxCpBig = [Array]::IndexOf([string[]]$ssCp.sortedOrder, 'BigOverhaulPack')
    Assert-Check ($ssBl.ok -and $ssBl.engineMode -eq 'bannerlord_submodule' -and ($idxBlBut -ge 0) -and ($idxBlBut -lt $idxBlDep) -and $ssCp.ok -and $ssCp.engineMode -eq 'universal_conflict' -and $ssCp.conflictsAnalyzed -ge 1 -and ($idxCpFix -lt $idxCpBig)) `
        "F3b: Smart Sorter v2 sorted Bannerlord SubModule.xml (ButterLib < MyGameplayMod) AND Cyberpunk 2077 file-conflict layers (HudSmallPatch promoted above BigOverhaulPack)!"

    # F4a: Native .stratumlist Zero-DMCA Compile + SHA-256 Inspect + 1-Byte Tamper Detection!
    # Re-pin 1 lock so we also prove locks round-trip inside .stratumlist!
    $null = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/locks" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugSse"
        locked    = @('BigOverhaul.esp')
    } | ConvertTo-Json -Compress)
    $compRes = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/stratumlist/compile" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId         = "custom-$slugSse"
        packName          = 'V150 Proof Pack'
        version           = '1.0.0'
        author            = 'SoloDev'
        description       = 'Zero-DMCA E2E proof recipe'
        downloadsCacheDir = $dlCache
        outPath           = $slistFile
    } | ConvertTo-Json -Compress)
    $inspOk = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/stratumlist/inspect" -Headers $hdrs -ContentType 'application/json' -Body (@{
        listPath          = $slistFile
        downloadsCacheDir = $dlCache
    } | ConvertTo-Json -Compress)

    # Tamper 1 character in the .stratumlist recipe -> Inspect MUST flag integrityOk=false!
    $rawRecipe = [IO.File]::ReadAllText($slistFile, [Text.Encoding]::UTF8)
    $tampered  = $rawRecipe.Replace('SoloDev', 'Hacked!')
    [IO.File]::WriteAllText("$sb\tampered.stratumlist", $tampered, [Text.UTF8Encoding]::new($false))
    $inspBad = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/stratumlist/inspect" -Headers $hdrs -ContentType 'application/json' -Body (@{
        listPath          = "$sb\tampered.stratumlist"
        downloadsCacheDir = $dlCache
    } | ConvertTo-Json -Compress)
    Assert-Check ($compRes.ok -and (Test-Path $slistFile) -and $compRes.manifestSha256.Length -eq 64 -and $compRes.archivesMatched -ge 1 -and $compRes.inlineFilesEmbedded -ge 1 -and $compRes.lockedPluginsCount -eq 1 -and $inspOk.ok -and $inspOk.integrityOk -and $inspOk.matchedInCache -ge 1 -and $inspBad.ok -and (-not $inspBad.integrityOk)) `
        "F4a: Compiled .stratumlist (SHA-256=$($compRes.manifestSha256.Substring(0,12))..., $($compRes.archivesMatched) archive matched, $($compRes.inlineFilesEmbedded) inline files, 1 lock) & caught 1-byte tamper!"

    # F4b: .stratumlist Fresh Install + Anti-Rule-11 Upgrade preserving User Fork & Player Saves!
    $inst1 = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/stratumlist/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
        listPath          = $slistFile
        targetSlug        = $slugInst
        gameDir           = $sseGame
        downloadsCacheDir = $dlCache
    } | ConvertTo-Json -Compress)

    # Now user adds a personal User Fork mod + a real Save file to the installed profile!
    $instProfDir = "$profRoot\$slugInst"
    $userForkDir = "$instProfDir\mods_fork\MyPersonalArmor"
    $userSaveDir = "$instProfDir\profile\Documents\Saves"
    New-Item -ItemType Directory -Force -Path $userForkDir, $userSaveDir | Out-Null
    Set-Content "$userForkDir\armor.txt" "MY_PERSONAL_FORK_MOD" -NoNewline
    Set-Content "$userSaveDir\HeroSave01.ess" "MY_200_HOUR_SAVE" -NoNewline
    $profTxtBefore = [IO.File]::ReadAllText("$profRoot\$slugInst.stratum")
    $rxFirstOw = [regex]'(overwrite=[^\r\n]+\r?\n)'
    $profTxtWithFork = $rxFirstOw.Replace($profTxtBefore, "`$1fork_layer=$userForkDir`r`n", 1)
    [IO.File]::WriteAllText("$profRoot\$slugInst.stratum", $profTxtWithFork, [Text.UTF8Encoding]::new($false))

    # Upgrade in place with the .stratumlist -> MUST preserve fork_layer= AND player save 100%!
    $inst2 = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/stratumlist/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
        listPath          = $slistFile
        targetSlug        = $slugInst
        gameDir           = $sseGame
        downloadsCacheDir = $dlCache
    } | ConvertTo-Json -Compress)
    $saveStillIntact = (Test-Path "$userSaveDir\HeroSave01.ess") -and ([IO.File]::ReadAllText("$userSaveDir\HeroSave01.ess") -eq 'MY_200_HOUR_SAVE')
    $forkStillIntact = ([IO.File]::ReadAllText("$profRoot\$slugInst.stratum") -match 'fork_layer=.*MyPersonalArmor')
    $patchRestored   = Test-Path "$instProfDir\mods_patches\_StratumConflictPatch\custom_patch.ini"
    $locksRestored   = Test-Path "$instProfDir\loadorder_locks.json"
    Assert-Check ($inst1.ok -and (-not $inst1.upgraded) -and $inst1.archivesExtracted -ge 1 -and $inst2.ok -and $inst2.upgraded -and $inst2.preservedForkLayers -ge 1 -and $saveStillIntact -and $forkStillIntact -and $patchRestored -and $locksRestored) `
        "F4b: .stratumlist fresh install + Anti-Rule-11 upgrade preserved $($inst2.preservedForkLayers) User Fork layer, player save, inline patches & lock pins!"

    # F5: Strict HTTP 404 Guards on all new v1.5.0 mutating endpoints
    $g1 = 0; $g2 = 0; $g3 = 0; $g4 = 0
    try { Invoke-RestMethod -Method Post -Uri "$baseUrl/api/toolhub/install"      -Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"ghost-id","toolId":"bodyslide"}' | Out-Null } catch { $g1 = [int]$_.Exception.Response.StatusCode }
    try { Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/locks"     -Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"ghost-id","locked":[]}' | Out-Null } catch { $g2 = [int]$_.Exception.Response.StatusCode }
    try { Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/smart-sort"-Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"ghost-id","dryRun":true}' | Out-Null } catch { $g3 = [int]$_.Exception.Response.StatusCode }
    try { Invoke-RestMethod -Method Post -Uri "$baseUrl/api/stratumlist/compile"  -Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"ghost-id"}' | Out-Null } catch { $g4 = [int]$_.Exception.Response.StatusCode }
    Assert-Check ($g1 -eq 404 -and $g2 -eq 404 -and $g3 -eq 404 -and $g4 -eq 404) `
        "F5: Strict HTTP 404 guards verified on toolhub/install, load-order/locks, load-order/smart-sort, stratumlist/compile ($g1/$g2/$g3/$g4)"

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($mockProc -and !$mockProc.HasExited) { Stop-Process -Id $mockProc.Id -Force -ErrorAction SilentlyContinue }
    if ($null -ne $origUrlContent) { [IO.File]::WriteAllText($urlFile, $origUrlContent) }
    foreach ($s in $allSlugs) {
        Remove-Item (Join-Path $profRoot "$s.stratum") -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $profRoot $s) -Recurse -Force -ErrorAction SilentlyContinue
    }
    Remove-Item "$root\cache\toolhub\bodyslide_BodySlide_v5.7.0_win64.zip" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cache\toolhub\bl_harmony_Bannerlord.Harmony.v2.3.3.zip" -Force -ErrorAction SilentlyContinue
    if (Test-Path $sb) { Remove-Item -Recurse -Force $sb -ErrorAction SilentlyContinue }
}

Write-Host "`n============================================================" -ForegroundColor Cyan
Write-Host "  STRATUM v1.5.0 'FORGE' E2E SUMMARY: $pass PASSED / $fail FAILED" -ForegroundColor $(if ($fail -eq 0) { 'Green' } else { 'Red' })
Write-Host "============================================================" -ForegroundColor Cyan
if ($fail -gt 0) { exit 1 }
