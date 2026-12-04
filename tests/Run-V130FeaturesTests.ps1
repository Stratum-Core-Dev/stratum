$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root   = 'D:\StratumWorkspace'
$uiExe  = "$root\build\StratumUI.exe"
$urlFile = "$root\ui\server_url.txt"
$profRoot = "$root\profiles"
$profSlug = "v130_e2e_test_$(Get-Random -Minimum 10000 -Maximum 99999)"
$profDir  = Join-Path $profRoot $profSlug
$sb       = "$root\tests\_tmp_v130_sandbox"

$pass = 0; $fail = 0
function Assert-Check([bool]$cond, [string]$msg) {
    if ($cond) { $script:pass++; Write-Host "[PASS] $msg" -ForegroundColor Green }
    else       { $script:fail++; Write-Host "[FAIL] $msg" -ForegroundColor Red }
}

function New-Tes4Plugin([string]$path, [string[]]$masters, [uint32]$flags = 0) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $subMs = New-Object System.IO.MemoryStream
    $subBw = New-Object System.IO.BinaryWriter($subMs)
    $subBw.Write([System.Text.Encoding]::ASCII.GetBytes('HEDR'))
    $subBw.Write([uint16]12)
    $subBw.Write([single]1.0)
    $subBw.Write([uint32]0)
    $subBw.Write([uint32]0x800)
    foreach ($m in $masters) {
        $mBytes = [System.Text.Encoding]::UTF8.GetBytes($m + "`0")
        $subBw.Write([System.Text.Encoding]::ASCII.GetBytes('MAST'))
        $subBw.Write([uint16]$mBytes.Length)
        $subBw.Write($mBytes)
    }
    $subBw.Flush()
    $payload = $subMs.ToArray()

    $bw.Write([System.Text.Encoding]::ASCII.GetBytes('TES4'))
    $bw.Write([uint32]$payload.Length)
    $bw.Write([uint32]$flags)
    $bw.Write([uint32]0)
    $bw.Write([uint32]0)
    $bw.Write([uint16]131)
    $bw.Write([uint16]0)
    $bw.Write($payload)
    $bw.Flush()
    [System.IO.File]::WriteAllBytes($path, $ms.ToArray())
}

Write-Host "=== STRATUM v1.3.0 Features E2E Suite (VFS Tools + Drag-and-Drop + TES4 MAST Auto-Sort) ===" -ForegroundColor Cyan

# L1: 8-Locale Key Parity + UI Wiring
$locDir = "$root\ui\web\locales"
$en = Get-Content "$locDir\en.json" -Raw -Encoding UTF8 | ConvertFrom-Json
$enKeys = ($en.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
$allLocOk = $true
foreach ($f in (Get-ChildItem $locDir -Filter '*.json')) {
    $j = Get-Content $f.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $keys = ($j.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
    $miss = $enKeys | Where-Object { $keys -notcontains $_ }
    $ext  = $keys   | Where-Object { $enKeys -notcontains $_ }
    if ($miss.Count -ne 0 -or $ext.Count -ne 0) { $allLocOk = $false; Write-Host "  Locale mismatch $($f.Name)" }
}
Assert-Check $allLocOk "L1: All 8 locale packs have 100% key parity ($($enKeys.Count) keys)"

$htmlRaw = Get-Content "$root\ui\web\index.html" -Raw -Encoding UTF8
$jsRaw   = Get-Content "$root\ui\web\app.js" -Raw -Encoding UTF8
Assert-Check ($htmlRaw -match 'id="archToolsBtn"' -and $htmlRaw -match 'id="archAutoSortBtn"' -and $htmlRaw -match 'id="toolsStage"' -and $jsRaw -match "addEventListener\('dragstart'" -and $jsRaw -match '/api/load-order/(auto-sort|smart-sort)') `
    "L2: Native Alien Monolith UI wires VFS Tools modal, Auto-Sort/Smart Sorter button, and Mod Drag-and-Drop"

$origUrlContent = if (Test-Path $urlFile) { [IO.File]::ReadAllText($urlFile) } else { $null }
$uiProc = $null

try {
    if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }
    if (Test-Path $profDir) { Remove-Item -Recurse -Force $profDir }

    $gameDir  = "$sb\FakeFO4"
    $modsDir  = "$profDir\mods"
    $modA     = "$modsDir\01_CoreMaster"
    $modB     = "$modsDir\02_PatchesAndBodySlide"
    $owData   = "$profDir\overwrite\Data"
    $appData  = "$profDir\profile\AppData"
    $docsDir  = "$profDir\profile\Documents"
    $virtDocs = "$sb\VirtDocs"
    $virtApp  = "$sb\VirtApp"

    New-Item -ItemType Directory -Force -Path "$gameDir\Data", $modA, "$modB\CalienteTools\BodySlide", $owData, $appData, $docsDir, $virtDocs, $virtApp | Out-Null
    Set-Content "$gameDir\Fallout4.exe" "FAKE_FO4_BIN" -NoNewline
    # Place FO4Edit.exe in gameDir and BodySlide x64.exe inside VFS mod layer
    Set-Content "$gameDir\FO4Edit.exe" "FAKE_FO4EDIT" -NoNewline
    Set-Content "$modB\CalienteTools\BodySlide\BodySlide x64.exe" "FAKE_BODYSLIDE" -NoNewline
    Set-Content "$modA\vfs_probe_marker.txt" "HELLO_FROM_STRATUM_VFS_LAYER" -NoNewline

    # Real binary TES4 plugins with master dependencies + flags
    New-Tes4Plugin "$gameDir\Data\Fallout4.esm" @() 0x0001
    New-Tes4Plugin "$modA\MasterLib.esm" @('Fallout4.esm') 0x0001
    New-Tes4Plugin "$modB\AddonBase.esp" @('Fallout4.esm', 'MasterLib.esm') 0x0200
    New-Tes4Plugin "$modB\PatchChild.esp" @('Fallout4.esm', 'MasterLib.esm', 'AddonBase.esp') 0x0000
    New-Tes4Plugin "$modB\StratumTurbo_01.esp" @('Fallout4.esm') 0x0200
    New-Tes4Plugin "$modB\MasterFlaggedHelper.esp" @('Fallout4.esm', 'MasterLib.esm') 0x0001

    # Intentionally inverted plugins.txt!
    $brokenPlugins = @(
        '# Broken plugins order',
        '*StratumTurbo_01.esp',
        '*PatchChild.esp',
        '*AddonBase.esp',
        '*MasterFlaggedHelper.esp',
        '*MasterLib.esm'
    ) -join "`r`n"
    [IO.File]::WriteAllText("$appData\plugins.txt", $brokenPlugins + "`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$appData\loadorder.txt", "Fallout4.esm`r`nStratumTurbo_01.esp`r`nPatchChild.esp`r`nAddonBase.esp`r`nMasterFlaggedHelper.esp`r`nMasterLib.esm`r`n", [Text.UTF8Encoding]::new($false))

    # Write clean .stratum profile inside profiles/<slug>.stratum
    $stratumPath = Join-Path $profRoot "$profSlug.stratum"
    $stratumTxt = @(
        "# engine=fallout4",
        "# game_name=Fallout 4",
        "# display_name=V130 E2E Sandbox",
        "",
        "[root]",
        "virtual=$gameDir\Data",
        "overwrite=$owData",
        "layer=$modB",
        "layer=$modA",
        "",
        "[root]",
        "virtual=$virtApp",
        "isolate=1",
        "overwrite=$appData",
        "",
        "[root]",
        "virtual=$virtDocs",
        "isolate=1",
        "overwrite=$docsDir"
    ) -join "`r`n"
    [IO.File]::WriteAllText($stratumPath, $stratumTxt + "`r`n", [Text.UTF8Encoding]::new($false))

    # Start isolated StratumUI.exe --server-only on ephemeral port
    Remove-Item $urlFile -Force -ErrorAction SilentlyContinue
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -WorkingDirectory $root -WindowStyle Hidden -PassThru
    $dl = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 120 }
    if (!(Test-Path $urlFile)) { throw "StratumUI --server-only did not publish server_url.txt" }
    $uri     = [Uri]((Get-Content $urlFile -Raw).Trim())
    $baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs    = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }
    Write-Host "Server ready at $baseUrl (profile=$profSlug)" -ForegroundColor DarkGray

    $profId = "custom-$profSlug"
    # Verify our profile is discovered
    $profs = Invoke-RestMethod "$baseUrl/api/profiles" -Headers $hdrs
    $foundProf = $profs.profiles | Where-Object { $_.id -eq $profId -or $_.slug -eq $profSlug } | Select-Object -First 1
    if ($foundProf) { $profId = $foundProf.id }
    Assert-Check ($null -ne $foundProf) "T0: Sandbox profile discovered ($profId)"

    # T1: Auto-discovery of external VFS tools (gameDir + zero-I/O VFS layer)
    $toolsRes = Invoke-RestMethod "$baseUrl/api/tools?profileId=$profId" -Headers $hdrs
    $hasFo4Edit   = @($toolsRes.tools | Where-Object { $_.name -eq 'FO4Edit' -and $_.autoDetected -eq $true }).Count -eq 1
    $hasBodySlide = @($toolsRes.tools | Where-Object { $_.name -eq 'BodySlide x64' -and $_.autoDetected -eq $true }).Count -eq 1
    if (-not ($hasFo4Edit -and $hasBodySlide)) { Write-Host "  [DEBUG T1] tools=$(($toolsRes.tools | ConvertTo-Json -Compress))" -ForegroundColor Yellow }
    Assert-Check ($toolsRes.ok -and $hasFo4Edit -and $hasBodySlide) `
        "T1: GET /api/tools auto-detected FO4Edit (gameDir) AND BodySlide x64 (VFS mod layer)"

    # T2: Add, persist, and remove custom VFS tool
    $cmdExe = "$env:SystemRoot\System32\cmd.exe"
    $addBody = @{ profileId = $profId; name = "VFS Probe Shell"; exePath = $cmdExe; args = "/c echo ok"; category = "Test" } | ConvertTo-Json -Compress
    $addRes = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tools/add" -Headers $hdrs -ContentType 'application/json' -Body $addBody
    $toolsAfterAdd = Invoke-RestMethod "$baseUrl/api/tools?profileId=$profId" -Headers $hdrs
    $foundCustom = @($toolsAfterAdd.tools | Where-Object { $_.id -eq $addRes.id -and $_.autoDetected -eq $false }).Count -eq 1
    Assert-Check ($addRes.ok -and $foundCustom) "T2a: POST /api/tools/add persists custom tool in stratum_tools.json"

    # T3: LIVE VFS Tool Launch through StratumRun.exe + StratumVFS_x64.dll!
    # The child cmd.exe reads virtualized Data\vfs_probe_marker.txt and writes COW output Data\tool_generated.txt!
    $probeReadOut = "$sb\tool_read_result.txt"
    $liveArgs = "/c type `"$gameDir\Data\vfs_probe_marker.txt`" > `"$probeReadOut`" && echo GENERATED_BY_VFS_TOOL > `"$gameDir\Data\tool_generated.txt`""
    $launchBody = @{ profileId = $profId; exePath = $cmdExe; args = $liveArgs; waitForExit = $true; timeoutMs = 15000 } | ConvertTo-Json -Compress
    $launchRes = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tools/launch" -Headers $hdrs -ContentType 'application/json' -Body $launchBody
    $readTxt = if (Test-Path $probeReadOut) { (Get-Content $probeReadOut -Raw).Trim() } else { '' }
    $cowFile = "$owData\tool_generated.txt"
    $cowTxt  = if (Test-Path $cowFile) { (Get-Content $cowFile -Raw).Trim() } else { '' }
    $vanillaUntouched = -not (Test-Path "$gameDir\Data\tool_generated.txt")
    Assert-Check ($launchRes.ok -and $launchRes.exitCode -eq 0 -and $readTxt -eq 'HELLO_FROM_STRATUM_VFS_LAYER' -and $cowTxt -eq 'GENERATED_BY_VFS_TOOL' -and $vanillaUntouched) `
        "T3: LIVE POST /api/tools/launch ran inside StratumVFS (read VFS layer, COW wrote overwrite\Data, vanilla Data untouched!)"

    # T2b: Remove custom tool
    $remBody = @{ profileId = $profId; id = $addRes.id } | ConvertTo-Json -Compress
    $remRes = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tools/remove" -Headers $hdrs -ContentType 'application/json' -Body $remBody
    $toolsAfterRem = Invoke-RestMethod "$baseUrl/api/tools?profileId=$profId" -Headers $hdrs
    $stillCustom = @($toolsAfterRem.tools | Where-Object { $_.id -eq $addRes.id }).Count
    Assert-Check ($remRes.ok -and $remRes.removed -and $stillCustom -eq 0) "T2b: POST /api/tools/remove cleanly deletes custom tool"

    # T4: TES4 MAST Auto-Sort fixes inverted masters, keeps ESM/Master-flagged above ESP, keeps StratumTurbo at bottom, creates snapshot!
    $sortBody = @{ profileId = $profId } | ConvertTo-Json -Compress
    $sortRes = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/auto-sort" -Headers $hdrs -ContentType 'application/json' -Body $sortBody
    $loAfter = (Invoke-RestMethod "$baseUrl/api/load-order?profileId=$profId" -Headers $hdrs).entries | ForEach-Object { $_.name }
    $expectedOrder = @('MasterLib.esm', 'MasterFlaggedHelper.esp', 'AddonBase.esp', 'PatchChild.esp', 'StratumTurbo_01.esp')
    $orderMatches = (($loAfter -join '|') -eq ($expectedOrder -join '|'))
    $snapExists = (-not [string]::IsNullOrEmpty($sortRes.backupSnapshotId)) -and (Test-Path "$profDir\snapshots\$($sortRes.backupSnapshotId)\snapshot.json")
    Assert-Check ($sortRes.ok -and $orderMatches -and $sortRes.inversionsFixed -ge 3 -and $sortRes.inversionsAfter -eq 0 -and $sortRes.missingMasters.Count -eq 0 -and $snapExists) `
        "T4a: TES4 MAST Auto-Sort fixed master inversions & tiers ($($loAfter -join ' -> ')) + saved snapshot $($sortRes.backupSnapshotId)"

    # T4b: Idempotency on second run
    $sortRes2 = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/auto-sort" -Headers $hdrs -ContentType 'application/json' -Body $sortBody
    Assert-Check ($sortRes2.ok -and $sortRes2.movedCount -eq 0 -and $sortRes2.inversionsFixed -eq 0) `
        "T4b: TES4 MAST Auto-Sort is strictly idempotent (movedCount=0 on second run)"

    # T5: Missing Master detection + Cycle breaker safety (even WITHOUT manual refresh, Auto-Sort auto-discovers newly added ESPs!)
    New-Tes4Plugin "$modB\BrokenOrphan.esp" @('Fallout4.esm', 'GhostMissingMaster.esm') 0x0000
    New-Tes4Plugin "$modB\CycleA.esp" @('Fallout4.esm', 'CycleB.esp') 0x0000
    New-Tes4Plugin "$modB\CycleB.esp" @('Fallout4.esm', 'CycleA.esp') 0x0000
    $curTxt = [IO.File]::ReadAllText("$appData\plugins.txt")
    [IO.File]::WriteAllText("$appData\plugins.txt", $curTxt + "*BrokenOrphan.esp`r`n*CycleA.esp`r`n*CycleB.esp`r`n", [Text.UTF8Encoding]::new($false))
    $sortRes3 = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/auto-sort" -Headers $hdrs -ContentType 'application/json' -Body $sortBody
    $hasGhostMiss = @($sortRes3.missingMasters | Where-Object { $_.plugin -eq 'BrokenOrphan.esp' -and $_.master -eq 'GhostMissingMaster.esm' }).Count -eq 1
    if (-not ($hasGhostMiss -and $sortRes3.cyclesBroken -eq 1)) { Write-Host "  [DEBUG T5] sortRes3=$($sortRes3 | ConvertTo-Json -Compress)" -ForegroundColor Yellow }
    Assert-Check ($sortRes3.ok -and $hasGhostMiss -and $sortRes3.cyclesBroken -eq 1 -and $sortRes3.totalPlugins -eq 8) `
        "T5: TES4 MAST detects missing master (GhostMissingMaster.esm) and deterministically breaks A<->B cycle (cyclesBroken=1)"

    # T6: 404 safety guard on unknown profileId for new mutating endpoints
    $got404Sort = $false
    try { Invoke-RestMethod -Method Post -Uri "$baseUrl/api/load-order/auto-sort" -Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"nonexistent_ghost"}' | Out-Null }
    catch { if ($_.Exception.Response.StatusCode.value__ -eq 404) { $got404Sort = $true } }
    $got404Tool = $false
    try { Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tools/add" -Headers $hdrs -ContentType 'application/json' -Body ('{"profileId":"nonexistent_ghost","exePath":"' + ($cmdExe -replace '\\','\\') + '"}') | Out-Null }
    catch { if ($_.Exception.Response.StatusCode.value__ -eq 404) { $got404Tool = $true } }
    Assert-Check ($got404Sort -and $got404Tool) "T6: New mutating routes return strict HTTP 404 for unknown profileId"

    # T7: Parallel Nexus Collections Pipeline (4x concurrent CDN downloads + .sha256_index.json + instant 429 halt!)
    $nexKeyFile = "$root\stratum.nexus.json"
    $hadNexKey  = Test-Path $nexKeyFile
    $savedNexKey = if ($hadNexKey) { [IO.File]::ReadAllText($nexKeyFile) } else { $null }
    $mockParProc = $null
    $parSlug = "v130_par_col_$(Get-Random -Minimum 10000 -Maximum 99999)"
    try {
        $parZipDir = "$sb\par_zips"
        New-Item -ItemType Directory -Force -Path "$parZipDir\src\Data" | Out-Null
        'PARALLEL_MOD_PAYLOAD' | Set-Content -NoNewline "$parZipDir\src\Data\par_test.txt"
        $parZip = "$parZipDir\par_mod.zip"
        Compress-Archive -Path "$parZipDir\src\*" -DestinationPath $parZip -Force
        $parPortFile = "$sb\par_mock_port.txt"
        $parStatFile = "$sb\par_mock_stats.json"
        $parJs = @'
const http = require('http');
const fs = require('fs');
const zipBuf = fs.readFileSync(process.argv[2]);
const portFile = process.argv[3];
const statFile = process.argv[4];
let inFlight = 0, maxConcurrent = 0, totalCdnReqs = 0, rate429Reqs = 0;
let mode429 = false;
const srv = http.createServer((req, res) => {
  const u = req.url;
  if (u === '/mode/429') { mode429 = true; res.writeHead(200); res.end('ok'); return; }
  if (u === '/v1/users/validate.json') {
    res.writeHead(200, { 'Content-Type': 'application/json', 'X-RL-Daily-Limit': '2500', 'X-RL-Daily-Remaining': '2400', 'X-RL-Hourly-Limit': '100', 'X-RL-Hourly-Remaining': '90' });
    res.end(JSON.stringify({ user_id: 99, name: 'ParTester', is_premium: true, is_supporter: true }));
    return;
  }
  if (u === '/v2/graphql') {
    const mods = [];
    for (let i = 1; i <= 6; i++) {
      mods.push({ optional: false, fileId: 91000 + i, file: { fileId: 91000 + i, name: 'ParMod ' + i, uri: 'par_mod_' + i + '.zip', size: 2, version: '1.0', mod: { modId: 81000 + i, name: 'ParMod_' + i, game: { domainName: 'fallout4' } } } });
    }
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ data: { collectionRevision: { revisionNumber: 1, fileSize: 1024, collection: { name: 'ParCol', summary: 'Test', user: { name: 'Tester' } }, modFiles: mods } } }));
    return;
  }
  if (u.includes('/download_link.json')) {
    if (mode429) {
      rate429Reqs++;
      fs.writeFileSync(statFile, JSON.stringify({ maxConcurrent, totalCdnReqs, rate429Reqs }));
      res.writeHead(429, { 'Content-Type': 'application/json', 'X-RL-Daily-Remaining': '0', 'X-RL-Hourly-Remaining': '0' });
      res.end('{"message":"Rate limit exceeded"}');
      return;
    }
    const p = srv.address().port;
    res.writeHead(200, { 'Content-Type': 'application/json', 'X-RL-Daily-Remaining': '2399', 'X-RL-Hourly-Remaining': '89' });
    res.end(JSON.stringify([{ name: 'LocalCDN', URI: `http://127.0.0.1:${p}/cdn/file.zip` }]));
    return;
  }
  if (u.startsWith('/cdn/')) {
    totalCdnReqs++;
    inFlight++;
    if (inFlight > maxConcurrent) maxConcurrent = inFlight;
    fs.writeFileSync(statFile, JSON.stringify({ maxConcurrent, totalCdnReqs, rate429Reqs }));
    setTimeout(() => {
      inFlight--;
      res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': String(zipBuf.length) });
      res.end(zipBuf);
    }, 300);
    return;
  }
  res.writeHead(404); res.end('{}');
});
srv.listen(0, '127.0.0.1', () => {
  fs.writeFileSync(portFile, String(srv.address().port));
});
'@
        $parJsPath = "$sb\par_mock.js"
        [IO.File]::WriteAllText($parJsPath, $parJs, [Text.UTF8Encoding]::new($false))
        $mockParProc = Start-Process -FilePath 'node' -ArgumentList @($parJsPath, $parZip, $parPortFile, $parStatFile) -PassThru -WindowStyle Hidden
        $dlP = (Get-Date).AddSeconds(8)
        while (!(Test-Path $parPortFile) -and (Get-Date) -lt $dlP) { Start-Sleep -Milliseconds 80 }
        $parPort = (Get-Content $parPortFile -Raw).Trim()
        $parHost = "http://127.0.0.1:$parPort"

        # Clean any leftover test archives
        for ($k = 1; $k -le 6; $k++) { Remove-Item "$root\cas_cache\nexus_downloads\fallout4_$(91000+$k)_*" -Force -ErrorAction SilentlyContinue }

        $null = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/nexus/connect" -Headers $hdrs -ContentType 'application/json' -Body (@{ apiKey = 'PAR_TEST_KEY'; customApiHost = $parHost } | ConvertTo-Json -Compress)
        $swPar = [Diagnostics.Stopwatch]::StartNew()
        $null = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/nexus/collection/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
            url = 'https://next.nexusmods.com/fallout4/collections/par999/revisions/1'
            includeOptional = $false; createNewProfile = $true; profileName = $parSlug; gameDir = $gameDir; customApiHost = $parHost
        } | ConvertTo-Json -Compress)
        $parJob = $null
        for ($i = 0; $i -lt 60; $i++) {
            Start-Sleep -Milliseconds 120
            $parJob = Invoke-RestMethod "$baseUrl/api/nexus/job" -Headers $hdrs
            if (-not $parJob.running) { break }
        }
        $swPar.Stop()
        $stats = Get-Content $parStatFile -Raw | ConvertFrom-Json
        $shaIdxFile = "$root\cas_cache\nexus_downloads\.sha256_index.json"
        $shaIdxOk = (Test-Path $shaIdxFile) -and ((Get-Content $shaIdxFile -Raw) -match 'fallout4_91001_')
        Assert-Check ($parJob.state -eq 'DONE' -and $parJob.installedMods -eq 6 -and $stats.maxConcurrent -ge 3 -and $shaIdxOk) `
            "T7a: Parallel Nexus pipeline achieved $($stats.maxConcurrent)x concurrent CDN downloads (6 mods in $([math]::Round($swPar.Elapsed.TotalMilliseconds))ms) + populated .sha256_index.json"

        # T7b: Instant shared atomic halt on HTTP 429 (RATE_LIMITED, <= 1 call burned via auth gate!)
        for ($k = 1; $k -le 6; $k++) { Remove-Item "$root\cas_cache\nexus_downloads\fallout4_$(91000+$k)_*" -Force -ErrorAction SilentlyContinue }
        $null = Invoke-RestMethod "$parHost/mode/429"
        $null = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/nexus/collection/install" -Headers $hdrs -ContentType 'application/json' -Body (@{
            url = 'https://next.nexusmods.com/fallout4/collections/par999/revisions/1'
            includeOptional = $false; createNewProfile = $false; profileId = "custom-$parSlug"; customApiHost = $parHost
        } | ConvertTo-Json -Compress)
        $halt429 = $null
        for ($i = 0; $i -lt 40; $i++) {
            Start-Sleep -Milliseconds 100
            $halt429 = Invoke-RestMethod "$baseUrl/api/nexus/job" -Headers $hdrs
            if (-not $halt429.running) { break }
        }
        $stats2 = Get-Content $parStatFile -Raw | ConvertFrom-Json
        Assert-Check ($halt429.state -eq 'RATE_LIMITED' -and $stats2.rate429Reqs -eq 1) `
            "T7b: Shared atomic halt stopped all workers on first HTTP 429 (state=RATE_LIMITED, exactly $($stats2.rate429Reqs) API call!)"
    }
    finally {
        if ($mockParProc -and -not $mockParProc.HasExited) { Stop-Process -Id $mockParProc.Id -Force -ErrorAction SilentlyContinue }
        for ($k = 1; $k -le 6; $k++) { Remove-Item "$root\cas_cache\nexus_downloads\fallout4_$(91000+$k)_*" -Force -ErrorAction SilentlyContinue }
        Remove-Item "$root\profiles\$parSlug.stratum" -Force -ErrorAction SilentlyContinue
        Remove-Item "$root\profiles\$parSlug" -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item "$root\cache\nexus_meta_cache.json" -Force -ErrorAction SilentlyContinue
        if ($hadNexKey) { [IO.File]::WriteAllText($nexKeyFile, $savedNexKey, [Text.UTF8Encoding]::new($false)) }
        else { Remove-Item $nexKeyFile -Force -ErrorAction SilentlyContinue }
    }
}
finally {
    if ($uiProc -and -not $uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($null -ne $origUrlContent) { [IO.File]::WriteAllText($urlFile, $origUrlContent, [Text.UTF8Encoding]::new($false)) }
    if (Test-Path (Join-Path $profRoot "$profSlug.stratum")) { Remove-Item -Force (Join-Path $profRoot "$profSlug.stratum") -ErrorAction SilentlyContinue }
    if (Test-Path $profDir) { Remove-Item -Recurse -Force $profDir -ErrorAction SilentlyContinue }
    if (Test-Path $sb) { Remove-Item -Recurse -Force $sb -ErrorAction SilentlyContinue }
}

Write-Host "`n=== SUMMARY: $pass PASSED, $fail FAILED ===" -ForegroundColor $(if ($fail -eq 0) { 'Green' } else { 'Red' })
if ($fail -ne 0) { exit 1 }
