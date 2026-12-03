$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root = 'D:\StratumWorkspace'
$packExe = "$root\build\StratumPack.exe"
$runExe  = "$root\build\StratumRun.exe"
$vfsDll  = "$root\build\StratumVFS_x64.dll"
$uiExe   = "$root\build\StratumUI.exe"

$pass = 0; $fail = 0
function Assert-Check([bool]$cond, [string]$msg) {
    if ($cond) { $script:pass++; Write-Host "[PASS] $msg" }
    else       { $script:fail++; Write-Host "[FAIL] $msg" }
}

# Helper: writes a real binary Bethesda TES4 .esp/.esm header with arbitrary MAST subrecords
function New-Tes4Plugin([string]$path, [string[]]$masters) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    # Build subrecords payload first: HEDR (12 bytes) + MAST subrecords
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

    # 24-byte TES4 record header
    $bw.Write([System.Text.Encoding]::ASCII.GetBytes('TES4'))
    $bw.Write([uint32]$payload.Length)
    $bw.Write([uint32]0)
    $bw.Write([uint32]0)
    $bw.Write([uint32]0)
    $bw.Write([uint16]131)
    $bw.Write([uint16]0)
    $bw.Write($payload)
    $bw.Flush()
    [System.IO.File]::WriteAllBytes($path, $ms.ToArray())
}

# 1. Verify all 8 locales have 100% key parity
$locDir = "$root\ui\web\locales"
$en = Get-Content "$locDir\en.json" -Raw -Encoding UTF8 | ConvertFrom-Json
$enKeys = ($en.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
$allLocOk = $true
foreach ($f in (Get-ChildItem $locDir -Filter '*.json')) {
    $j = Get-Content $f.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $keys = ($j.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
    $miss = $enKeys | Where-Object { $keys -notcontains $_ }
    $ext  = $keys   | Where-Object { $enKeys -notcontains $_ }
    if ($miss.Count -ne 0 -or $ext.Count -ne 0) { $allLocOk = $false; Write-Host "  Locale mismatch $($f.Name): miss=$miss ext=$ext" }
}
Assert-Check $allLocOk "A1: All 8 locale packs have 100% key parity ($($enKeys.Count) keys each)"

# 2. Setup isolated Anti-Rule-11 sandbox
$sb = "$root\tests\anti_rule11_sandbox"
if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }
$gameDir  = "$sb\FakeGame"
$modsV1   = "$sb\ModsV1"
$modsV2   = "$sb\ModsV2"
$repoV1   = "$sb\RepoV1"
$repoV2   = "$sb\RepoV2"
$deltaDir = "$sb\DeltaV1toV2"
$instDir  = "$sb\InstalledPack"
$userMod  = "$sb\UserExternalMod\My_AntiRule11_WeaponRetex"
$virtDocs = "$sb\FakeRealDocs"
$virtApp  = "$sb\FakeRealAppData"

New-Item -ItemType Directory -Force -Path "$gameDir\Data", "$modsV1\BaseTextures\textures", "$modsV1\BaseCore", "$modsV1\ObsoleteMod", `
    "$modsV2\BaseTextures\textures", "$modsV2\BaseCore", "$userMod\textures", $virtDocs, $virtApp | Out-Null

Set-Content "$gameDir\Fallout4.exe" "FAKE_GAME_BIN_1.10.163" -NoNewline
New-Tes4Plugin "$gameDir\Data\Fallout4.esm" @()

Set-Content "$modsV1\BaseTextures\textures\armor.dds" "BASE_ARMOR_V1" -NoNewline
Set-Content "$modsV1\BaseCore\base_only.txt" "BASE_CORE_V1" -NoNewline
Set-Content "$modsV1\ObsoleteMod\old_junk.txt" "OLD_JUNK_V1" -NoNewline
New-Tes4Plugin "$modsV1\ObsoleteMod\OldRemovedMaster.esp" @('Fallout4.esm')

Set-Content "$modsV2\BaseTextures\textures\armor.dds" "BASE_ARMOR_V2_UPDATED" -NoNewline
Set-Content "$modsV2\BaseCore\base_only.txt" "BASE_CORE_V2_UPDATED" -NoNewline

Set-Content "$userMod\textures\armor.dds" "USER_FORK_CUSTOM_ARMOR_DDS" -NoNewline
Set-Content "$userMod\UserCustom.txt" "USER_FORK_EXCLUSIVE_FILE" -NoNewline
# User Fork plugin depends on Fallout4.esm (stays) + OldRemovedMaster.esp (removed in v2!)
New-Tes4Plugin "$userMod\UserForkPatch.esp" @('Fallout4.esm', 'OldRemovedMaster.esp')

# 3. Compile & install Base Pack v1.0
& $packExe compile --name "AntiR11Pack" --version "1.0" --game $gameDir --mods $modsV1 --out $repoV1 | Out-Null
Assert-Check ($LASTEXITCODE -eq 0) "A2: Compiled Base Pack v1.0"

& $packExe install --repo $repoV1 --game $gameDir --target $instDir --hardlink --docs-root $virtDocs --appdata-root $virtApp | Out-Null
Assert-Check ($LASTEXITCODE -eq 0 -and (Test-Path "$instDir\antir11pack.stratum")) "A3: Installed Base Pack v1.0 with --hardlink + fork_overwrite"

New-Item -ItemType Directory -Force -Path "$instDir\profile\Documents\Saves" | Out-Null
Set-Content "$instDir\profile\Documents\Saves\Save1_Sanctuary.fos" "PLAYER_SAVE_DATA_SAFE" -NoNewline

# 4. Pin User Fork Mod via StratumPack fork-add --copy
$faOut = (& $packExe fork-add --target $instDir --mod $userMod --copy) | Out-String
Assert-Check ($LASTEXITCODE -eq 0 -and $faOut -match 'Pinned User Fork Layer' -and (Test-Path "$instDir\user_fork\My_AntiRule11_WeaponRetex\UserCustom.txt")) "A4: StratumPack fork-add --copy pinned User Fork Layer"

$flOut = (& $packExe fork-list --target $instDir) | Out-String
Assert-Check ($LASTEXITCODE -eq 0 -and $flOut -match 'count=1') "A5: StratumPack fork-list reports 1 active User Fork layer"

# 5. Live StratumRun + StratumVFS check BEFORE delta update (v1.0 + User Fork + ForkOverwrite CoW write!)
$cmdExe = "$env:SystemRoot\System32\cmd.exe"
$probeOut1 = "$sb\probe_v1.txt"
$batch1 = "$sb\probe1.cmd"
Set-Content $batch1 "@echo off`r`ntype `"$gameDir\Data\textures\armor.dds`" > `"$probeOut1`"`r`necho.>> `"$probeOut1`"`r`ntype `"$gameDir\Data\base_only.txt`" >> `"$probeOut1`"`r`necho.>> `"$probeOut1`"`r`ntype `"$gameDir\Data\UserCustom.txt`" >> `"$probeOut1`"`r`nmkdir `"$gameDir\Data\meshes`" 2>nul`r`necho BODYSLIDE_GEN_V1> `"$gameDir\Data\meshes\BodySlide_Output.nif`"`r`n"
& $runExe --quiet --wait-tree "$instDir\antir11pack.stratum" $vfsDll $cmdExe /c "`"$batch1`""
$v1Res = if (Test-Path $probeOut1) { ((Get-Content $probeOut1) | ForEach-Object { $_.Trim() } | Where-Object { $_ }) -join ',' } else { '' }
Assert-Check ($v1Res -eq 'USER_FORK_CUSTOM_ARMOR_DDS,BASE_CORE_V1,USER_FORK_EXCLUSIVE_FILE') "A6: Live VFS v1.0 serves User Fork override + custom file over Base v1 ($v1Res)"

# Verify ForkOverwrite CoW Isolation!
$inForkOw = Test-Path "$instDir\overwrite\ForkData\meshes\BodySlide_Output.nif"
$inBaseOw = Test-Path "$instDir\overwrite\Data\meshes\BodySlide_Output.nif"
Assert-Check ($inForkOw -and -not $inBaseOw) "A7: Runtime generator output routed strictly to ForkOverwrite (Base OverwriteData untouched!)"

# 6. Compile Base Pack v2.0 (removes OldRemovedMaster.esp!), generate delta, and apply-delta!
& $packExe compile --name "AntiR11Pack" --version "2.0" --game $gameDir --mods $modsV2 --out $repoV2 | Out-Null
& $packExe diff --from "$repoV1\manifest.spack.json" --to "$repoV2\manifest.spack.json" --to-repo $repoV2 --out $deltaDir | Out-Null
$deltaOut = (& $packExe apply-delta --delta $deltaDir --target $instDir --game $gameDir --hardlink --docs-root $virtDocs --appdata-root $virtApp) | Out-String
Assert-Check ($LASTEXITCODE -eq 0 -and $deltaOut -match 'preservedForks=1' -and $deltaOut -match 'forkOverridesBase=1') "A8: apply-delta v1->v2 succeeded with preservedForks=1 & forkOverridesBase=1"
Assert-Check ($deltaOut -match 'orphanedMasters=1' -and $deltaOut -match 'OldRemovedMaster.esp') "A9: apply-delta detected orphaned TES4 master (UserForkPatch.esp -> OldRemovedMaster.esp)!"
Assert-Check ($deltaOut -match 'forkRebuildNeeded=1' -and (Test-Path "$instDir\.fork_rebuild_needed.json")) "A10: apply-delta emitted ForkOverwrite rebuild advisory (.fork_rebuild_needed.json)"

$saveSurvives = (Get-Content "$instDir\profile\Documents\Saves\Save1_Sanctuary.fos" -Raw) -eq 'PLAYER_SAVE_DATA_SAFE'
$forkSurvives = (Test-Path "$instDir\user_fork\My_AntiRule11_WeaponRetex\textures\armor.dds") -and (Test-Path "$instDir\user_fork\My_AntiRule11_WeaponRetex\UserCustom.txt")
$obsoletePruned = -not (Test-Path "$instDir\mods\ObsoleteMod\old_junk.txt")
Assert-Check ($saveSurvives -and $forkSurvives -and $obsoletePruned) "A11: After apply-delta — Save intact, User Fork intact, obsolete base mod pruned"

# 7. Live StratumRun + StratumVFS check AFTER delta update (normal Fork mode -> v2.0 + User Fork winning!)
$probeOut2 = "$sb\probe_v2.txt"
$batch2 = "$sb\probe2.cmd"
Set-Content $batch2 "@echo off`r`ntype `"$gameDir\Data\textures\armor.dds`" > `"$probeOut2`"`r`necho.>> `"$probeOut2`"`r`ntype `"$gameDir\Data\base_only.txt`" >> `"$probeOut2`"`r`necho.>> `"$probeOut2`"`r`ntype `"$gameDir\Data\UserCustom.txt`" >> `"$probeOut2`"`r`n"
& $runExe --quiet --wait-tree "$instDir\antir11pack.stratum" $vfsDll $cmdExe /c "`"$batch2`""
$v2Res = if (Test-Path $probeOut2) { ((Get-Content $probeOut2) | ForEach-Object { $_.Trim() } | Where-Object { $_ }) -join ',' } else { '' }
Assert-Check ($v2Res -eq 'USER_FORK_CUSTOM_ARMOR_DDS,BASE_CORE_V2_UPDATED,USER_FORK_EXCLUSIVE_FILE') "A12: Live VFS v2.0 serves Base v2.0 + preserved User Fork override ($v2Res)"

# 8. Live CLEAN TEST MODE (--clean-base) check: User Fork AND ForkOverwrite muted without deleting anything!
$probeClean = "$sb\probe_clean.txt"
$batchClean = "$sb\probe_clean.cmd"
Set-Content $batchClean "@echo off`r`ntype `"$gameDir\Data\textures\armor.dds`" > `"$probeClean`"`r`necho.>> `"$probeClean`"`r`ntype `"$gameDir\Data\base_only.txt`" >> `"$probeClean`"`r`necho.>> `"$probeClean`"`r`nif exist `"$gameDir\Data\UserCustom.txt`" (echo FORK_LEAKED>> `"$probeClean`") else (echo FORK_MUTED>> `"$probeClean`")`r`nif exist `"$gameDir\Data\meshes\BodySlide_Output.nif`" (echo OW_LEAKED>> `"$probeClean`") else (echo OW_MUTED>> `"$probeClean`")`r`n"
& $runExe --quiet --wait-tree --clean-base "$instDir\antir11pack.stratum" $vfsDll $cmdExe /c "`"$batchClean`""
$cleanRes = if (Test-Path $probeClean) { ((Get-Content $probeClean) | ForEach-Object { $_.Trim() } | Where-Object { $_ }) -join ',' } else { '' }
Assert-Check ($cleanRes -eq 'BASE_ARMOR_V2_UPDATED,BASE_CORE_V2_UPDATED,FORK_MUTED,OW_MUTED') "A13: CLEAN TEST MODE (--clean-base) muted User Fork & ForkOverwrite cleanly ($cleanRes)"

# 9. Live StratumUI Backend API test (orphaned masters, rebuild banner, Clean Test Mode toggle, Fork CRUD)
$profDir = "$root\profiles"
New-Item -ItemType Directory -Force -Path $profDir | Out-Null
$tmpProf = "$profDir\antir11_ui_test.stratum"
Copy-Item "$instDir\antir11pack.stratum" $tmpProf -Force
Copy-Item "$instDir\.fork_rebuild_needed.json" "$profDir\.fork_rebuild_needed.json" -Force

$urlFile = "$root\ui\server_url.txt"
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru
$url = $null
for ($i = 0; $i -lt 35; $i++) {
    if (Test-Path $urlFile) { $url = (Get-Content $urlFile -Raw).Trim(); break }
    Start-Sleep -Milliseconds 150
}
try {
    $uri  = [Uri]$url
    $base = "$($uri.Scheme)://$($uri.Authority)"
    $tok  = $uri.Query.Split('=')[1]
    $hdr  = @{ 'X-Stratum-Token' = $tok }
    $pidTest = 'custom-antir11_ui_test'

    $ly1 = Invoke-RestMethod -Uri "$base/api/layers?profileId=$pidTest&refresh=1" -Headers $hdr
    Assert-Check ($ly1.forkModCount -eq 1 -and $ly1.orphanedMasterCount -eq 1 -and $ly1.mods[0].missingMasters[0] -eq 'UserForkPatch.esp -> OldRemovedMaster.esp') "A14: StratumUI /api/layers flags orphaned TES4 master on User Fork mod"
    Assert-Check ($ly1.forkRebuildNeeded -eq $true -and $ly1.forkOverwriteFiles -eq 1) "A15: StratumUI /api/layers surfaces ForkOverwrite rebuild advisory banner"

    $cf1 = Invoke-RestMethod -Uri "$base/api/mod-conflicts?profileId=$pidTest&index=0" -Headers $hdr
    Assert-Check ($cf1.missingMasters.Count -eq 1 -and $cf1.conflicts[0].thisWins -eq $true) "A16: Conflict Inspector exposes both missingMasters & Fork-over-Base conflict"

    $cm1 = Invoke-RestMethod -Uri "$base/api/fork/clean-mode" -Method Post -Headers $hdr -Body '{"enabled":true}' -ContentType 'application/json'
    $tel = Invoke-RestMethod -Uri "$base/api/telemetry" -Headers $hdr
    Assert-Check ($cm1.ok -and $cm1.cleanTestMode -eq $true -and $tel.cleanTestMode -eq $true) "A17: POST /api/fork/clean-mode toggles Clean Test Mode in telemetry"
    Invoke-RestMethod -Uri "$base/api/fork/clean-mode" -Method Post -Headers $hdr -Body '{"enabled":false}' -ContentType 'application/json' | Out-Null

    $ack = Invoke-RestMethod -Uri "$base/api/fork/ack-rebuild" -Method Post -Headers $hdr -Body (@{ profileId = $pidTest } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($ack.ok -and -not (Test-Path "$profDir\.fork_rebuild_needed.json")) "A18: POST /api/fork/ack-rebuild clears ForkOverwrite rebuild advisory"

    $addRes = Invoke-RestMethod -Uri "$base/api/fork/add" -Method Post -Headers $hdr -Body (@{ profileId = $pidTest; createEmpty = $true; name = 'UI_Created_Patch' } | ConvertTo-Json) -ContentType 'application/json'
    $remRes = Invoke-RestMethod -Uri "$base/api/fork/remove" -Method Post -Headers $hdr -Body (@{ profileId = $pidTest; index = 0 } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($addRes.ok -and $remRes.ok -and (Test-Path $addRes.path)) "A19: Fork add + safe non-destructive unlink verified (files kept on disk)"

    $togRes = Invoke-RestMethod -Uri "$base/api/fork/toggle-zone" -Method Post -Headers $hdr -Body (@{ profileId = $pidTest; index = 1 } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($togRes.ok -and $togRes.isFork -eq $true) "A20: POST /api/fork/toggle-zone promoted Base layer to User Fork cleanly"
} finally {
    Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue
    if (Test-Path $urlFile) { Remove-Item $urlFile -Force -ErrorAction SilentlyContinue }
    if (Test-Path $tmpProf) { Remove-Item $tmpProf -Force -ErrorAction SilentlyContinue }
    if (Test-Path "$profDir\.fork_rebuild_needed.json") { Remove-Item "$profDir\.fork_rebuild_needed.json" -Force -ErrorAction SilentlyContinue }
    if (Test-Path "$profDir\user_fork\UI_Created_Patch") { Remove-Item -Recurse -Force "$profDir\user_fork\UI_Created_Patch" -ErrorAction SilentlyContinue }
}

Write-Host "`n=== ANTI-RULE-11 PRO E2E SUITE: PASS=$pass FAIL=$fail ==="
if ($fail -gt 0) { exit 1 }
