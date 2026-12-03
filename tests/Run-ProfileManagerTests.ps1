$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$ws = 'D:\StratumWorkspace'
$uiExe = Join-Path $ws 'build\StratumUI.exe'
$urlFile = Join-Path $ws 'ui\server_url.txt'

$pass = 0
$fail = 0
function Assert-True($cond, $msg) {
    if ($cond) { Write-Host "[PASS] $msg" -ForegroundColor Green; $script:pass++ }
    else       { Write-Host "[FAIL] $msg" -ForegroundColor Red;   $script:fail++ }
}

Write-Host "=== STRATUM Profile Manager, Zero-Copy Clone, Storage & Safe Delete E2E Suite ==="

$slugA = "_qa_pm_alpha"
$slugB = "_qa_pm_beta"
$pidA  = "custom-$slugA"
$pidB  = "custom-$slugB"
$profDirA = Join-Path $ws "profiles\$slugA"
$profFileA = Join-Path $ws "profiles\$slugA.stratum"
$profDirB = Join-Path $ws "profiles\$slugB"
$profFileB = Join-Path $ws "profiles\$slugB.stratum"
$mockGame  = Join-Path $ws "tests\_tmp_pm_game"
$cloneIds = @()

function Cleanup-Temp {
    foreach ($cid in $script:cloneIds) {
        if ($cid -and $cid.StartsWith('custom-')) {
            $cs = $cid.Substring(7)
            $cf = Join-Path $ws "profiles\$cs.stratum"
            $cd = Join-Path $ws "profiles\$cs"
            if (Test-Path $cf) { Remove-Item $cf -Force -ErrorAction SilentlyContinue }
            if (Test-Path $cd) { Remove-Item $cd -Recurse -Force -ErrorAction SilentlyContinue }
        }
    }
    foreach ($p in @($profFileA, "$profFileA.vfs.log", $profDirA, $profFileB, "$profFileB.vfs.log", $profDirB, $mockGame)) {
        if (Test-Path $p) { Remove-Item $p -Recurse -Force -ErrorAction SilentlyContinue }
    }
}

Cleanup-Temp

# Setup isolated mock game + 2 temporary profiles (NEVER touches real user profiles!)
New-Item -ItemType Directory -Path "$mockGame\Data", "$profDirA\mods\ModOne", "$profDirA\downloads", "$profDirA\overwrite\Data", "$profDirA\overwrite\Root", "$profDirA\overwrite\ForkData", "$profDirA\profile\Documents\Saves", "$profDirA\profile\AppData", "$profDirA\manifest" -Force | Out-Null
New-Item -ItemType Directory -Path "$profDirB\mods\ModTwo", "$profDirB\overwrite\Data", "$profDirB\overwrite\Root", "$profDirB\overwrite\ForkData" -Force | Out-Null

# Exact byte sizes for deterministic storage assertions
[IO.File]::WriteAllBytes("$profDirA\mods\ModOne\texture.dds", (New-Object byte[] 4096))
[IO.File]::WriteAllBytes("$profDirA\downloads\archive_a.zip", (New-Object byte[] 8192))
[IO.File]::WriteAllBytes("$profDirA\downloads\archive_b.7z",  (New-Object byte[] 2048))
[IO.File]::WriteAllText("$profDirA\downloads\KEEP_NOTE.txt", "do not delete non-archive", [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText("$profDirA\profile\AppData\plugins.txt", "*ModOne.esp`r`n", [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText("$profDirA\profile\Documents\SkyrimCustom.ini", "[Display]`r`niSize W=1920`r`n", [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllBytes("$profDirA\profile\Documents\Saves\HeavySave.ess", (New-Object byte[] 16384))
[IO.File]::WriteAllText("$profDirA\manifest\collection.json", '{"info":{"name":"QA Manifest Collection Name"}}', [Text.UTF8Encoding]::new($false))

$stratumContentA = @"
# STRATUM QA Profile Alpha
# engine=skyrimse

[root]
virtual=$mockGame
overwrite=$profDirA\overwrite\Root

[root]
virtual=$mockGame\Data
overwrite=$profDirA\overwrite\Data
fork_overwrite=$profDirA\overwrite\ForkData
layer=$profDirA\mods\ModOne

[root]
virtual=C:\Users\QA\Documents\My Games\Skyrim Special Edition
overwrite=$profDirA\profile\Documents
isolate=1

[root]
virtual=C:\Users\QA\AppData\Local\Skyrim Special Edition
overwrite=$profDirA\profile\AppData
isolate=1
"@
[IO.File]::WriteAllText($profFileA, $stratumContentA, [Text.UTF8Encoding]::new($false))

$stratumContentB = @"
# STRATUM QA Profile Beta
# engine=fallout4
# display_name=QA Beta Custom Title

[root]
virtual=$mockGame\Data
overwrite=$profDirB\overwrite\Data
layer=$profDirB\mods\ModTwo
"@
[IO.File]::WriteAllText($profFileB, $stratumContentB, [Text.UTF8Encoding]::new($false))

# Launch StratumUI --server-only
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
$dl = (Get-Date).AddSeconds(12)
while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
if (!(Test-Path $urlFile)) { try { $uiProc.Kill() } catch {}; Cleanup-Temp; throw "StratumUI failed to bind" }
$uri = [Uri]((Get-Content $urlFile -Raw).Trim())
$baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
$hdr = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

try {
    # ---------------- T1: displayName Resolution (collection.json + # display_name= + real profiles) ----------------
    $profs = (Invoke-RestMethod "$baseUrl/api/profiles" -Headers $hdr).profiles
    $pA = $profs | Where-Object { $_.id -eq $pidA }
    $pB = $profs | Where-Object { $_.id -eq $pidB }
    $realCp = $profs | Where-Object { $_.id -eq 'custom-nexus_cyberpunk2077_iszwwe' }
    $cpOk = ($null -eq $realCp) -or ($realCp.displayName -match 'Night City|Cyberpunk')
    Assert-True ($null -ne $pA -and $pA.displayName -eq 'QA Manifest Collection Name' -and $pA.slug -eq $slugA -and $pA.isBuiltIn -eq $false -and $null -ne $pB -and $pB.displayName -eq 'QA Beta Custom Title' -and $cpOk) `
        "T1: GET /api/profiles resolved displayName from collection.json ('$($pA.displayName)'), # display_name= ('$($pB.displayName)'), real CP77=('$($realCp.displayName)')"

    # ---------------- T2: Rename Profile (UTF-8 Cyrillic) ----------------
    $renName = "Кибер-Тест Профиль v2"
    $renBody = [Text.Encoding]::UTF8.GetBytes((@{ profileId = $pidA; displayName = $renName } | ConvertTo-Json))
    $renRes = Invoke-RestMethod "$baseUrl/api/profiles/rename" -Method Post -Headers $hdr -ContentType 'application/json; charset=utf-8' -Body $renBody
    $pAAfter = ((Invoke-RestMethod "$baseUrl/api/profiles" -Headers $hdr).profiles | Where-Object { $_.id -eq $pidA })
    $rawAfter = [IO.File]::ReadAllText($profFileA, [Text.UTF8Encoding]::new($false))
    Assert-True ($renRes.ok -eq $true -and $pAAfter.displayName -eq $renName -and $rawAfter.Contains("layer=$profDirA\mods\ModOne")) `
        "T2: POST /api/profiles/rename persisted UTF-8 displayName='$($pAAfter.displayName)' while keeping all layers intact"

    # ---------------- T3: Zero-Copy Clone ----------------
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $cloneBody = [Text.Encoding]::UTF8.GetBytes((@{ profileId = $pidA; newName = "QA ZeroCopy Клон" } | ConvertTo-Json))
    $clRes = Invoke-RestMethod "$baseUrl/api/profiles/clone" -Method Post -Headers $hdr -ContentType 'application/json; charset=utf-8' -Body $cloneBody
    $sw.Stop()
    if ($clRes.profileId) { $script:cloneIds += $clRes.profileId }
    $clRaw = if ($clRes.profilePath -and (Test-Path $clRes.profilePath)) { [IO.File]::ReadAllText($clRes.profilePath, [Text.UTF8Encoding]::new($false)) } else { "" }
    $clPlugins = Join-Path $clRes.profileDir "profile\AppData\plugins.txt"
    $clIni     = Join-Path $clRes.profileDir "profile\Documents\SkyrimCustom.ini"
    $clSaves   = Join-Path $clRes.profileDir "profile\Documents\Saves\HeavySave.ess"
    $clModsDir = Join-Path $clRes.profileDir "mods"
    Assert-True ($clRes.ok -eq $true -and $clRes.zeroCopy -eq $true -and $clRes.displayName -eq "QA ZeroCopy Клон" `
        -and $clRaw.Contains("layer=$profDirA\mods\ModOne") `
        -and $clRaw.Contains("overwrite=$($clRes.profileDir)\overwrite\Data") `
        -and (Test-Path $clPlugins) -and (Test-Path $clIni) -and !(Test-Path $clSaves) -and !(Test-Path $clModsDir)) `
        "T3: POST /api/profiles/clone created Zero-Copy clone in $($sw.ElapsedMilliseconds)ms (0 MB mod copy, isolated overwrite, copied INIs/plugins.txt, skipped Saves)"

    # ---------------- T4: Storage Breakdown ----------------
    $stRes = Invoke-RestMethod "$baseUrl/api/profiles/storage?profileId=$pidA" -Headers $hdr
    Assert-True ($stRes.ok -eq $true -and $stRes.modsBytes -eq 4096 -and $stRes.downloadsBytes -ge 10240 -and $stRes.downloadsFiles -eq 3 -and $stRes.overwriteBytes -ge 16384 -and $stRes.totalBytes -gt 30000) `
        "T4: GET /api/profiles/storage reported exact bytes: mods=$($stRes.modsBytes), downloads=$($stRes.downloadsBytes) ($($stRes.downloadsFiles) files), ow=$($stRes.overwriteBytes), total=$($stRes.totalBytes)"

    # ---------------- T5: Clean Downloads Cache (Archives Only!) ----------------
    $cleanRes = Invoke-RestMethod "$baseUrl/api/profiles/clean-downloads" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = $pidA } | ConvertTo-Json)
    Assert-True ($cleanRes.ok -eq $true -and $cleanRes.removedFiles -eq 2 -and $cleanRes.freedBytes -eq 10240 `
        -and !(Test-Path "$profDirA\downloads\archive_a.zip") `
        -and !(Test-Path "$profDirA\downloads\archive_b.7z") `
        -and (Test-Path "$profDirA\downloads\KEEP_NOTE.txt") `
        -and (Test-Path "$profDirA\mods\ModOne\texture.dds")) `
        "T5: POST /api/profiles/clean-downloads purged 2 archives (10240 B) and left non-archive note & mods 100% intact"

    # ---------------- T6: Delete Modes (config_only vs full_delete) ----------------
    $delCfg = Invoke-RestMethod "$baseUrl/api/profiles/delete" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = $pidB; deleteFiles = $false } | ConvertTo-Json)
    $t6a = ($delCfg.ok -eq $true -and !(Test-Path $profFileB) -and (Test-Path "$profDirB\mods\ModTwo"))

    $delFull = Invoke-RestMethod "$baseUrl/api/profiles/delete" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = $pidA; deleteFiles = $true } | ConvertTo-Json)
    $t6b = ($delFull.ok -eq $true -and !(Test-Path $profFileA) -and !(Test-Path $profDirA))

    Assert-True ($t6a -and $t6b) `
        "T6: POST /api/profiles/delete verified both config_only (folder preserved=$t6a) and full_delete (folder purged=$t6b)"

    # ---------------- T7: Built-in Profile Protection ----------------
    $builtInDel = Invoke-RestMethod "$baseUrl/api/profiles/delete" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = "heavy-335"; deleteFiles = $true } | ConvertTo-Json)
    $builtInRenBlocked = $false
    try {
        Invoke-RestMethod "$baseUrl/api/profiles/rename" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = "heavy-335"; displayName = "Hack" } | ConvertTo-Json) | Out-Null
    } catch { $builtInRenBlocked = $true }
    Assert-True ($builtInDel.ok -eq $true -and $builtInDel.hiddenBuiltIn -eq $true -and $builtInRenBlocked -and (Test-Path "$ws\tests\fo4_heavy_bench\fo4_heavy.stratum")) `
        "T7: Built-in heavy-335 protected from rename and disk deletion (hiddenBuiltIn=True, bench file intact)"

    # ---------------- T8: Web UI & Landing v2 Integrity ----------------
    $idxHtml = [IO.File]::ReadAllText("$ws\ui\web\index.html")
    $appJs   = [IO.File]::ReadAllText("$ws\ui\web\app.js")
    $landV2  = [IO.File]::ReadAllText("$ws\docs\stratum_core_landing_v2.html")
    Assert-True ($idxHtml.Contains('id="btnProfileManager"') -and $idxHtml.Contains('id="profileManagerPopover"') `
        -and $idxHtml.Contains('id="tabContextMenu"') -and $idxHtml.Contains('id="renameProfileStage"') `
        -and $idxHtml.Contains('id="playerStorageBar"') -and $idxHtml.Contains('id="spane-plans"') `
        -and $idxHtml.Contains('id="purgeOverlay"') -and $appJs.Contains('/api/profiles/delete/status') `
        -and $appJs.Contains('/api/profiles/clone') -and $appJs.Contains('/api/profiles/clean-downloads') `
        -and $landV2.Contains('CYBERPUNK 2077 v2.5') -and $landV2.Contains('BANNERLORD v1.5.7') -and $landV2.Contains('STRATUM STUDIO')) `
        "T8: UI & Landing v2 verified (Tab Manager, Context Menu, Rename, Storage Bar, Blurred Purge Overlay, Plans Tab, 4-Game Landing v2)"

    # ---------------- T9: Async Purge + Live Progress Polling (/api/profiles/delete/status) ----------------
    $slugC = "_qa_pm_async"
    $pidC  = "custom-$slugC"
    $dirC  = Join-Path $ws "profiles\$slugC"
    $fileC = Join-Path $ws "profiles\$slugC.stratum"
    New-Item -ItemType Directory -Path "$dirC\mods\BigMod", "$dirC\downloads", "$dirC\overwrite\Data" -Force | Out-Null
    for ($i = 1; $i -le 40; $i++) {
        [IO.File]::WriteAllBytes("$dirC\mods\BigMod\asset_$i.bin", (New-Object byte[] 1024))
    }
    [IO.File]::WriteAllBytes("$dirC\downloads\pack_1.zip", (New-Object byte[] 4096))
    [IO.File]::WriteAllBytes("$dirC\downloads\pack_2.7z",  (New-Object byte[] 2048))
    [IO.File]::WriteAllText($fileC, "# engine=fallout4`r`n[root]`r`nvirtual=$mockGame\Data`r`noverwrite=$dirC\overwrite\Data`r`nlayer=$dirC\mods\BigMod`r`n", [Text.UTF8Encoding]::new($false))

    # 9a: Async clean-downloads
    $acStart = Invoke-RestMethod "$baseUrl/api/profiles/clean-downloads" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = $pidC; async = $true } | ConvertTo-Json)
    $acDone = $null
    for ($w = 0; $w -lt 60; $w++) {
        Start-Sleep -Milliseconds 50
        $acDone = Invoke-RestMethod "$baseUrl/api/profiles/delete/status" -Headers $hdr
        if ($acDone.done) { break }
    }

    # 9b: Async full delete with live progress
    $adStart = Invoke-RestMethod "$baseUrl/api/profiles/delete" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = $pidC; deleteFiles = $true; async = $true; expectedFiles = 40; expectedBytes = 40960 } | ConvertTo-Json)
    $adDone = $null
    for ($w = 0; $w -lt 60; $w++) {
        Start-Sleep -Milliseconds 50
        $adDone = Invoke-RestMethod "$baseUrl/api/profiles/delete/status" -Headers $hdr
        if ($adDone.done) { break }
    }
    Assert-True ($acStart.ok -eq $true -and $acStart.async -eq $true -and $acDone.done -eq $true -and $acDone.percent -eq 100 -and $acDone.deletedFiles -eq 2 -and $acDone.freedBytes -eq 6144 `
        -and $adStart.ok -eq $true -and $adStart.async -eq $true -and $adDone.done -eq $true -and $adDone.percent -eq 100 -and $adDone.deletedFiles -eq 40 -and $adDone.freedBytes -eq 40960 `
        -and !(Test-Path $fileC) -and !(Test-Path $dirC)) `
        "T9: Async clean-downloads (2 files, 6144 B, 100%) + Async full delete (40 files, 40960 B, 100%, dir purged) verified via /api/profiles/delete/status"

    # ---------------- T10: Bundled Mods + Manual External Mods (/api/profile/external-mods + apply-manifest) ----------------
    $slugD = "_qa_pm_ext"
    $pidD  = "custom-$slugD"
    $dirD  = Join-Path $ws "profiles\$slugD"
    $fileD = Join-Path $ws "profiles\$slugD.stratum"
    New-Item -ItemType Directory -Path "$dirD\mods", "$dirD\manual_mods", "$dirD\manifest\bundled\IvyBundledFix\Textures", "$dirD\overwrite\Data", "$dirD\_tmp_man_src\Data\Meshes" -Force | Out-Null
    [IO.File]::WriteAllText("$dirD\manifest\bundled\IvyBundledFix\Textures\fixed.dds", "DDS_BUNDLED_OK", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$dirD\_tmp_man_src\Data\Meshes\companion_ivy.nif", "NIF_MANUAL_OK", [Text.UTF8Encoding]::new($false))
    Compress-Archive -Path "$dirD\_tmp_man_src\*" -DestinationPath "$dirD\manual_mods\CompanionIvy6.1.zip" -Force
    Remove-Item "$dirD\_tmp_man_src" -Recurse -Force
    $extMeta = @{
        externalResources = @(
            @{ name = "IvyBundledFix"; resourceType = "bundle"; resourceUrl = ""; instructions = "" },
            @{ name = "ivy-facegen-2048-v2.0"; resourceType = "direct"; resourceUrl = "https://example.invalid/facegen.7z"; instructions = "" },
            @{ name = "CompanionIvy6.1"; resourceType = "browse"; resourceUrl = "https://www.loverslab.com/files/file/11260-meet-companion-ivy/"; instructions = "" },
            @{ name = "AAF_V1-8-1"; resourceType = "browse"; resourceUrl = "https://discord.com/invite/M3dNYeZNPk"; instructions = "" }
        )
    } | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText("$dirD\manifest\external_resources.json", $extMeta, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText($fileD, "# engine=fallout4`r`n[root]`r`nvirtual=$mockGame\Data`r`noverwrite=$dirD\overwrite\Data`r`n", [Text.UTF8Encoding]::new($false))

    $extInfo = Invoke-RestMethod "$baseUrl/api/profile/external-mods?profileId=$pidD" -Headers $hdr
    $ivyHit = $extInfo.browseItems | Where-Object { $_.name -eq 'CompanionIvy6.1' } | Select-Object -First 1
    $aafHit = $extInfo.browseItems | Where-Object { $_.name -eq 'AAF_V1-8-1' } | Select-Object -First 1
    $apRes  = Invoke-RestMethod "$baseUrl/api/nexus/collection/apply-manifest" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{ profileId = $pidD } | ConvertTo-Json)
    $strD   = [IO.File]::ReadAllText($fileD)
    $t10Ok  = ($extInfo.ok -eq $true -and $extInfo.bundleCount -eq 1 -and $extInfo.bundledDirExists -eq $true `
        -and $extInfo.directItems.Count -eq 1 -and $ivyHit.installed -eq $true -and $aafHit.installed -eq $false `
        -and $apRes.ok -eq $true -and $apRes.bundledMounted -eq 1 -and $apRes.manualExtracted -eq 1 `
        -and $strD.Contains('manifest\bundled\IvyBundledFix') -and $strD.Contains('_manual_CompanionIvy6.1') `
        -and (Test-Path "$dirD\mods\_manual_CompanionIvy6.1\Meshes\companion_ivy.nif"))
    Assert-True $t10Ok `
        "T10: Bundled (1) + Manual LoversLab archive (1) auto-extracted, matched in /api/profile/external-mods & mounted into .stratum!"
    Remove-Item $dirD, $fileD, "$fileD.vfs.log" -Recurse -Force -ErrorAction SilentlyContinue
}
finally {
    try { if ($uiProc -and !$uiProc.HasExited) { $uiProc.Kill(); $uiProc.WaitForExit(3000) | Out-Null } } catch {}
    Cleanup-Temp
}

Write-Host "`nSUMMARY: PASS=$pass FAIL=$fail"
if ($fail -gt 0) { exit 1 }
exit 0
