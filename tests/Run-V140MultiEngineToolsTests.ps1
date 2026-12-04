$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root     = 'D:\StratumWorkspace'
$uiExe    = "$root\build\StratumUI.exe"
$urlFile  = "$root\ui\server_url.txt"
$profRoot = "$root\profiles"
$sb       = "$root\tests\_tmp_v140_sandbox"
$rnd      = Get-Random -Minimum 10000 -Maximum 99999

$slugW3   = "v140_w3_$rnd"
$slugEr   = "v140_er_$rnd"
$slugUe   = "v140_ue_$rnd"
$slugCp   = "v140_cp_$rnd"
$slugFo4  = "v140_fo4_$rnd"
$allSlugs = @($slugW3, $slugEr, $slugUe, $slugCp, $slugFo4)

$pass = 0; $fail = 0
function Assert-Check([bool]$cond, [string]$msg) {
    if ($cond) { $script:pass++; Write-Host "[PASS] $msg" -ForegroundColor Green }
    else       { $script:fail++; Write-Host "[FAIL] $msg" -ForegroundColor Red }
}

# Build a genuine binary TES4 plugin with LVLI & FLST GRUPs for native C++20 binary merger E2E proof!
function New-Tes4ListPlugin([string]$path, [string[]]$masters, [uint32]$lvliFormId, [uint32]$lvloItemFid, [uint32]$flstFormId, [uint32]$flstEntryFid) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)

    # 1. TES4 Header
    $subMs = New-Object System.IO.MemoryStream
    $subBw = New-Object System.IO.BinaryWriter($subMs)
    $subBw.Write([Text.Encoding]::ASCII.GetBytes('HEDR'))
    $subBw.Write([uint16]12)
    $subBw.Write([single]1.0)
    $subBw.Write([uint32]4)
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
    $bw.Write([uint16]131); $bw.Write([uint16]0)
    $bw.Write($tes4Pay)

    # 2. GRUP LVLI with 1 LVLI record containing EDID + LLCT + LVLO
    $lSub = New-Object System.IO.MemoryStream; $lbw = New-Object System.IO.BinaryWriter($lSub)
    $ed = [Text.Encoding]::ASCII.GetBytes("LL_StratumTest`0")
    $lbw.Write([Text.Encoding]::ASCII.GetBytes('EDID')); $lbw.Write([uint16]$ed.Length); $lbw.Write($ed)
    $lbw.Write([Text.Encoding]::ASCII.GetBytes('LLCT')); $lbw.Write([uint16]1); $lbw.Write([byte]1)
    $lbw.Write([Text.Encoding]::ASCII.GetBytes('LVLO')); $lbw.Write([uint16]12)
    $lbw.Write([uint16]1); $lbw.Write([uint16]0); $lbw.Write([uint32]$lvloItemFid); $lbw.Write([uint16]1); $lbw.Write([uint16]0)
    $lbw.Flush(); $lPay = $lSub.ToArray()
    $grpLvliSize = 24 + 24 + $lPay.Length
    $bw.Write([Text.Encoding]::ASCII.GetBytes('GRUP')); $bw.Write([uint32]$grpLvliSize)
    $bw.Write([Text.Encoding]::ASCII.GetBytes('LVLI')); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes('LVLI')); $bw.Write([uint32]$lPay.Length)
    $bw.Write([uint32]0); $bw.Write([uint32]$lvliFormId); $bw.Write([uint32]0); $bw.Write([uint16]131); $bw.Write([uint16]0)
    $bw.Write($lPay)

    # 3. GRUP FLST with 1 FLST record containing EDID + LNAM
    $fSub = New-Object System.IO.MemoryStream; $fbw = New-Object System.IO.BinaryWriter($fSub)
    $ed2 = [Text.Encoding]::ASCII.GetBytes("FLST_StratumTest`0")
    $fbw.Write([Text.Encoding]::ASCII.GetBytes('EDID')); $fbw.Write([uint16]$ed2.Length); $fbw.Write($ed2)
    $fbw.Write([Text.Encoding]::ASCII.GetBytes('LNAM')); $fbw.Write([uint16]4); $fbw.Write([uint32]$flstEntryFid)
    $fbw.Flush(); $fPay = $fSub.ToArray()
    $grpFlstSize = 24 + 24 + $fPay.Length
    $bw.Write([Text.Encoding]::ASCII.GetBytes('GRUP')); $bw.Write([uint32]$grpFlstSize)
    $bw.Write([Text.Encoding]::ASCII.GetBytes('FLST')); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes('FLST')); $bw.Write([uint32]$fPay.Length)
    $bw.Write([uint32]0); $bw.Write([uint32]$flstFormId); $bw.Write([uint32]0); $bw.Write([uint16]131); $bw.Write([uint16]0)
    $bw.Write($fPay)

    $bw.Flush()
    [IO.File]::WriteAllBytes($path, $ms.ToArray())
}

Write-Host "=== STRATUM v1.4.0 Multi-Engine Catalog v2 + Tweak Studio + Native Conflict Patcher E2E Suite ===" -ForegroundColor Cyan

# E0: 8-Locale Parity & UI Wiring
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
Assert-Check ($locOk -and $htmlRaw -match 'id="archTweakStudioBtn"' -and $htmlRaw -match 'id="archPatcherBtn"' -and $htmlRaw -match 'id="tweakStage"' -and $htmlRaw -match 'id="patcherStage"') `
    "E0: All 8 locales 100% key parity ($($enKeys.Count) keys) + Tweak Studio & Patcher Alien Monolith UI wired"

$origUrlContent = if (Test-Path $urlFile) { [IO.File]::ReadAllText($urlFile) } else { $null }
$uiProc = $null

try {
    if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }
    foreach ($s in $allSlugs) {
        Remove-Item (Join-Path $profRoot "$s.stratum") -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $profRoot $s) -Recurse -Force -ErrorAction SilentlyContinue
    }

    # --- Setup 5 distinct multi-engine sandbox profiles (Witcher 3, Elden Ring, Palworld UE5, Cyberpunk 2077, Fallout 4) ---
    # 1. Witcher 3 (REDengine 3)
    $w3Game = "$sb\W3"; $w3Prof = "$profRoot\$slugW3"
    New-Item -ItemType Directory -Force -Path "$w3Game\mods", "$w3Prof\overwrite\Data", "$w3Prof\profile\Documents" | Out-Null
    Set-Content "$w3Game\WitcherScriptMerger.exe" "FAKE_W3_MERGER" -NoNewline
    [IO.File]::WriteAllText("$profRoot\$slugW3.stratum", "# engine=witcher3`r`n[root]`r`nvirtual=$w3Game\mods`r`noverwrite=$w3Prof\overwrite\Data`r`n[root]`r`nvirtual=$sb\VirtW3Docs`r`nisolate=1`r`noverwrite=$w3Prof\profile\Documents`r`n", [Text.UTF8Encoding]::new($false))

    # 2. Elden Ring (FromSoftware)
    $erGame = "$sb\ER"; $erProf = "$profRoot\$slugEr"
    New-Item -ItemType Directory -Force -Path "$erGame\Game", "$erProf\overwrite\Data", "$erProf\profile\Roaming" | Out-Null
    Set-Content "$erGame\Game\modengine2_launcher.exe" "FAKE_ME2" -NoNewline
    [IO.File]::WriteAllText("$profRoot\$slugEr.stratum", "# engine=eldenring`r`n[root]`r`nvirtual=$erGame\Game`r`noverwrite=$erProf\overwrite\Data`r`n[root]`r`nvirtual=$sb\VirtErRoam`r`nisolate=1`r`noverwrite=$erProf\profile\Roaming`r`n", [Text.UTF8Encoding]::new($false))

    # 3. Palworld (Unreal Engine 5) — tests Unreal Tweak Studio (Engine.ini + GameUserSettings.ini)
    $ueGame = "$sb\Palworld"; $ueProf = "$profRoot\$slugUe"
    New-Item -ItemType Directory -Force -Path "$ueGame\Pal\Content\Paks\~mods", "$ueProf\overwrite\Data", "$ueProf\profile\AppData\Config\Windows" | Out-Null
    [IO.File]::WriteAllText("$profRoot\$slugUe.stratum", "# engine=palworld`r`n[root]`r`nvirtual=$ueGame\Pal\Content\Paks\~mods`r`noverwrite=$ueProf\overwrite\Data`r`n[root]`r`nvirtual=$sb\VirtUeApp`r`nisolate=1`r`noverwrite=$ueProf\profile\AppData`r`n", [Text.UTF8Encoding]::new($false))

    # 4. Cyberpunk 2077 (REDengine 4) — tests CP2077 UserSettings.json Tweak Studio + 3-Way JSON/INI/YAML Conflict Patcher!
    $cpGame = "$sb\CP77"; $cpProf = "$profRoot\$slugCp"
    $cpModA = "$cpProf\mods\ModA_Base"; $cpModB = "$cpProf\mods\ModB_Override"
    New-Item -ItemType Directory -Force -Path $cpGame, "$cpModA\config", "$cpModA\r6\tweaks", "$cpModB\config", "$cpModB\r6\tweaks", "$cpProf\overwrite\Data", "$cpProf\profile\AppData" | Out-Null
    $cpUserOrig = '{"version":2,"data":[{"group_name":"/graphics/basic","options":[{"name":"MotionBlur","type":"bool","value":true},{"name":"FilmGrain","type":"bool","value":true}]}]}'
    [IO.File]::WriteAllText("$cpProf\profile\AppData\UserSettings.json", $cpUserOrig, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$cpModA\config\hud.json", '{"keepFromA":true,"shared":"fromA","nested":{"aOnly":42,"overlap":"A"}}', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$cpModB\config\hud.json", '{"addFromB":true,"shared":"fromB","nested":{"bOnly":99,"overlap":"B"}}', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$cpModA\config\tweaks.ini", "[Combat]`r`nDamageA=1.5`r`nSharedKey=Old`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$cpModB\config\tweaks.ini", "[Combat]`r`nDamageB=2.0`r`nSharedKey=New`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$cpModA\r6\tweaks\guns.yaml", "Items.PistolA:`r`n  damage: 50`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$cpModB\r6\tweaks\guns.yaml", "Items.RifleB:`r`n  damage: 90`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$profRoot\$slugCp.stratum", "# engine=cyberpunk2077`r`n[root]`r`nvirtual=$cpGame`r`noverwrite=$cpProf\overwrite\Data`r`nlayer=$cpModB`r`nlayer=$cpModA`r`n[root]`r`nvirtual=$sb\VirtCpApp`r`nisolate=1`r`noverwrite=$cpProf\profile\AppData`r`n", [Text.UTF8Encoding]::new($false))

    # 5. Fallout 4 (Creation Engine) — tests Creation Tweak Studio (BethINI) + Native Binary TES4 LVLI/FLST Merger (ESP-FE)!
    $fo4Game = "$sb\FO4"; $fo4Prof = "$profRoot\$slugFo4"
    $fo4ModA = "$fo4Prof\mods\WeaponsA"; $fo4ModB = "$fo4Prof\mods\WeaponsB"
    New-Item -ItemType Directory -Force -Path "$fo4Game\Data", $fo4ModA, $fo4ModB, "$fo4Prof\overwrite\Data", "$fo4Prof\profile\Documents", "$fo4Prof\profile\AppData" | Out-Null
    $fo4PrefsOrig = "; Keep my comment`r`n[Display]`r`niShadowMapResolution=4096`r`nfDirShadowDistance=14000`r`n"
    [IO.File]::WriteAllText("$fo4Prof\profile\Documents\Fallout4Prefs.ini", $fo4PrefsOrig, [Text.UTF8Encoding]::new($false))
    New-Tes4ListPlugin "$fo4ModA\WeaponsA.esp" @('Fallout4.esm') 0x0001A001 0x01000801 0x0002B002 0x01000901
    New-Tes4ListPlugin "$fo4ModB\WeaponsB.esp" @('Fallout4.esm') 0x0001A001 0x01000802 0x0002B002 0x01000902
    [IO.File]::WriteAllText("$fo4Prof\profile\AppData\plugins.txt", "*WeaponsA.esp`r`n*WeaponsB.esp`r`n*StratumTurbo_01.esp`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$profRoot\$slugFo4.stratum", "# engine=fallout4`r`n[root]`r`nvirtual=$fo4Game\Data`r`noverwrite=$fo4Prof\overwrite\Data`r`nlayer=$fo4ModB`r`nlayer=$fo4ModA`r`n[root]`r`nvirtual=$sb\VirtFo4App`r`nisolate=1`r`noverwrite=$fo4Prof\profile\AppData`r`n[root]`r`nvirtual=$sb\VirtFo4Docs`r`nisolate=1`r`noverwrite=$fo4Prof\profile\Documents`r`n", [Text.UTF8Encoding]::new($false))

    # Start isolated StratumUI --server-only
    Remove-Item $urlFile -Force -ErrorAction SilentlyContinue
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -WorkingDirectory $root -WindowStyle Hidden -PassThru
    $dl = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 120 }
    if (!(Test-Path $urlFile)) { throw "StratumUI --server-only did not start" }
    $uri     = [Uri]((Get-Content $urlFile -Raw).Trim())
    $baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs    = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

    # E1: Catalog v2 loads 50+ games across 12 engine archetypes!
    $eng = Invoke-RestMethod "$baseUrl/api/engines" -Headers $hdrs
    $archetypes = @($eng.engines | ForEach-Object { $_.archetype } | Sort-Object -Unique)
    Assert-Check ($eng.totalCount -ge 50 -and $archetypes.Count -ge 11 -and ($archetypes -contains 'unreal') -and ($archetypes -contains 'unity') -and ($archetypes -contains 're_engine') -and ($archetypes -contains 'fromsoftware') -and ($archetypes -contains 'paradox')) `
        "E1: Catalog v2 loaded $($eng.totalCount) games across $($archetypes.Count) engine archetypes ($($archetypes -join ', '))"

    # E2: Dynamic Per-Archetype VFS Tools Discovery on NON-Bethesda engines!
    $w3Tools = Invoke-RestMethod "$baseUrl/api/tools?profileId=custom-$slugW3" -Headers $hdrs
    $erTools = Invoke-RestMethod "$baseUrl/api/tools?profileId=custom-$slugEr" -Headers $hdrs
    $hasW3Merger = @($w3Tools.tools | Where-Object { $_.name -eq 'Witcher Script Merger' }).Count -eq 1
    $hasMe2      = @($erTools.tools | Where-Object { $_.name -eq 'ModEngine 2' }).Count -eq 1
    Assert-Check ($hasW3Merger -and $hasMe2) `
        "E2: Per-archetype VFS Tools auto-detected Witcher Script Merger (REDengine) AND ModEngine 2 (FromSoftware)"

    # E3a: Tweak Studio on Unreal Engine 5 (Palworld)
    $ueSchema = Invoke-RestMethod "$baseUrl/api/tweaks/schema?profileId=custom-$slugUe" -Headers $hdrs
    $ueApply  = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tweaks/apply" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugUe"
        values = @{ ue_motion_blur = "0"; ue_chrom_ab = "0"; ue_sg_shadow = "2"; ue_vsync = "False" }
    } | ConvertTo-Json -Compress)
    $engIni = [IO.File]::ReadAllText("$ueProf\profile\AppData\Config\Windows\Engine.ini")
    $gusIni = [IO.File]::ReadAllText("$ueProf\profile\AppData\Config\Windows\GameUserSettings.ini")
    $ueRev  = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tweaks/revert" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugUe" } | ConvertTo-Json -Compress)
    Assert-Check ($ueSchema.schemaName -eq 'unreal' -and $ueApply.ok -and $ueApply.filesModified -eq 2 -and ($engIni -match 'r\.MotionBlurQuality=0') -and ($gusIni -match 'bUseVSync=False') -and $ueRev.ok -and !(Test-Path "$ueProf\profile\AppData\Config\Windows\Engine.ini")) `
        "E3a: Tweak Studio (Unreal 4/5) patched Engine.ini + GameUserSettings.ini and reverted losslessly!"

    # E3b: Tweak Studio on Creation Engine (Built-in BethINI preserving comments + lossless revert!)
    $fo4Schema = Invoke-RestMethod "$baseUrl/api/tweaks/schema?profileId=custom-$slugFo4" -Headers $hdrs
    $fo4Apply  = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tweaks/apply" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugFo4"
        values = @{ loose_files = "1"; shadow_res = "2048"; shadow_dist = "5000" }
    } | ConvertTo-Json -Compress)
    $prefsAfter = [IO.File]::ReadAllText("$fo4Prof\profile\Documents\Fallout4Prefs.ini")
    $custAfter  = [IO.File]::ReadAllText("$fo4Prof\profile\Documents\Fallout4Custom.ini")
    $fo4Rev     = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tweaks/revert" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugFo4" } | ConvertTo-Json -Compress)
    $prefsRest  = [IO.File]::ReadAllText("$fo4Prof\profile\Documents\Fallout4Prefs.ini")
    Assert-Check ($fo4Schema.schemaName -eq 'creation' -and $fo4Apply.ok -and ($prefsAfter -match '; Keep my comment') -and ($prefsAfter -match 'iShadowMapResolution=2048') -and ($custAfter -match 'bInvalidateOlderFiles=1') -and $fo4Rev.ok -and ($prefsRest -eq $fo4PrefsOrig)) `
        "E3b: Tweak Studio (Creation / BethINI) preserved comments, patched Prefs+Custom INI, and restored verbatim original!"

    # E3c: Tweak Studio on REDengine 4 (Cyberpunk 2077 UserSettings.json!)
    $cpApply = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tweaks/apply" -Headers $hdrs -ContentType 'application/json' -Body (@{
        profileId = "custom-$slugCp"
        values = @{ red_motion_blur = "0"; red_film_grain = "0" }
    } | ConvertTo-Json -Compress)
    $cpJsonAfter = Get-Content "$cpProf\profile\AppData\UserSettings.json" -Raw | ConvertFrom-Json
    $mbOpt = $cpJsonAfter.data[0].options | Where-Object { $_.name -eq 'MotionBlur' }
    $fgOpt = $cpJsonAfter.data[0].options | Where-Object { $_.name -eq 'FilmGrain' }
    $cpRev = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/tweaks/revert" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugCp" } | ConvertTo-Json -Compress)
    Assert-Check ($cpApply.ok -and $mbOpt.value -eq $false -and $fgOpt.value -eq $false -and $cpRev.ok -and ([IO.File]::ReadAllText("$cpProf\profile\AppData\UserSettings.json") -eq $cpUserOrig)) `
        "E3c: Tweak Studio (REDengine 4) updated Cyberpunk 2077 UserSettings.json options[] and reverted cleanly!"

    # E4a: Native Conflict Patcher — Universal 3-Way JSON + INI + YAML Merger (Cyberpunk 2077)!
    $shaModAJson = (Get-FileHash "$cpModA\config\hud.json" -Algorithm SHA256).Hash
    $cpAn = Invoke-RestMethod "$baseUrl/api/patcher/analyze?profileId=custom-$slugCp" -Headers $hdrs
    $cpBd = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/patcher/build" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugCp" } | ConvertTo-Json -Compress)
    $mergedJson = Get-Content "$cpProf\mods_patches\_StratumConflictPatch\config\hud.json" -Raw | ConvertFrom-Json
    $mergedIni  = [IO.File]::ReadAllText("$cpProf\mods_patches\_StratumConflictPatch\config\tweaks.ini")
    $mergedYml  = [IO.File]::ReadAllText("$cpProf\mods_patches\_StratumConflictPatch\r6\tweaks\guns.yaml")
    $shaModAAft = (Get-FileHash "$cpModA\config\hud.json" -Algorithm SHA256).Hash
    $cpStTxt    = [IO.File]::ReadAllText("$profRoot\$slugCp.stratum")
    Assert-Check (
        $cpAn.textFilesMerged -eq 3 -and $cpBd.ok -and $cpBd.patchActive -and
        $mergedJson.keepFromA -eq $true -and $mergedJson.addFromB -eq $true -and $mergedJson.shared -eq 'fromB' -and
        $mergedJson.nested.aOnly -eq 42 -and $mergedJson.nested.bOnly -eq 99 -and $mergedJson.nested.overlap -eq 'B' -and
        ($mergedIni -match 'DamageA=1\.5') -and ($mergedIni -match 'DamageB=2\.0') -and ($mergedIni -match 'SharedKey=New') -and
        ($mergedYml -match 'Items\.PistolA:') -and ($mergedYml -match 'Items\.RifleB:') -and
        ($shaModAJson -eq $shaModAAft) -and ($cpStTxt -match '_StratumConflictPatch')
    ) "E4a: Universal 3-Way Patcher merged JSON+INI+YAML (rescued $($cpBd.textKeysRescued) keys), mounted _StratumConflictPatch & kept base mods immutable!"

    $cpPRev = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/patcher/revert" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugCp" } | ConvertTo-Json -Compress)
    Assert-Check ($cpPRev.ok -and !(Test-Path "$cpProf\mods_patches\_StratumConflictPatch") -and !([IO.File]::ReadAllText("$profRoot\$slugCp.stratum") -match '_StratumConflictPatch')) `
        "E4b: Conflict Patcher 1-click revert cleanly removed _StratumConflictPatch from disk and .stratum!"

    # E4c: Native Conflict Patcher — Creation Engine Binary TES4 LVLI + FLST Merger -> StratumMergedPatch.esp (ESP-FE 0x0200)!
    $fo4Bd = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/patcher/build" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugFo4" } | ConvertTo-Json -Compress)
    $espPath = "$fo4Prof\mods_patches\_StratumConflictPatch\StratumMergedPatch.esp"
    $espBytes = if (Test-Path $espPath) { [IO.File]::ReadAllBytes($espPath) } else { @() }
    $espMagic = if ($espBytes.Length -ge 12) { [Text.Encoding]::ASCII.GetString($espBytes, 0, 4) } else { '' }
    $espFlags = if ($espBytes.Length -ge 12) { [BitConverter]::ToUInt32($espBytes, 8) } else { 0 }
    $espAscii = [Text.Encoding]::ASCII.GetString($espBytes)
    $lvloMatches = ([regex]::Matches($espAscii, 'LVLO')).Count
    $lnamMatches = ([regex]::Matches($espAscii, 'LNAM')).Count
    $ptAfter = [IO.File]::ReadAllText("$fo4Prof\profile\AppData\plugins.txt")
    $idxMerged = $ptAfter.IndexOf('*StratumMergedPatch.esp')
    $idxTurbo  = $ptAfter.IndexOf('*StratumTurbo_01.esp')
    Assert-Check (
        $fo4Bd.ok -and $fo4Bd.tes4RecordsMerged -eq 2 -and $fo4Bd.tes4EntriesRescued -eq 2 -and
        $espMagic -eq 'TES4' -and (($espFlags -band 0x0200) -ne 0) -and
        $lvloMatches -eq 2 -and $lnamMatches -eq 2 -and
        ($espAscii -match 'WeaponsA\.esp') -and ($espAscii -match 'WeaponsB\.esp') -and
        $idxMerged -ge 0 -and $idxMerged -lt $idxTurbo
    ) "E4c: Native C++20 TES4 Binary Patcher synthesized ESL-flagged StratumMergedPatch.esp (LVLO=$lvloMatches, LNAM=$lnamMatches, pinned above StratumTurbo)!"

    $fo4PRev = Invoke-RestMethod -Method Post -Uri "$baseUrl/api/patcher/revert" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugFo4" } | ConvertTo-Json -Compress)
    Assert-Check ($fo4PRev.ok -and !(Test-Path $espPath) -and !([IO.File]::ReadAllText("$fo4Prof\profile\AppData\plugins.txt") -match 'StratumMergedPatch\.esp')) `
        "E4d: Creation Engine patch revert cleanly removed StratumMergedPatch.esp from disk & plugins.txt!"

    # E5: 404 Safety Guard on all 4 new v1.4.0 mutating POST routes
    $all404 = $true
    foreach ($ep in @('/api/tweaks/apply', '/api/tweaks/revert', '/api/patcher/build', '/api/patcher/revert')) {
        $got404 = $false
        try { Invoke-RestMethod -Method Post -Uri "$baseUrl$ep" -Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"ghost_v140"}' | Out-Null }
        catch { if ($_.Exception.Response.StatusCode.value__ -eq 404) { $got404 = $true } }
        if (-not $got404) { $all404 = $false; Write-Host "  Missing 404 on $ep" -ForegroundColor Red }
    }
    Assert-Check $all404 "E5: All 4 new v1.4.0 mutating POST endpoints return strict HTTP 404 on unknown profileId"

    # E6: Turbo VFS v3 — SHM v3 Zero-Syscall Metadata Cache + Self-Learning boot_hotset.idx + Async Hyper-Prewarm!
    $pwRoot = "$sb\Prewarm"
    $pwGame = "$pwRoot\Game\Data"
    $pwMod  = "$pwRoot\Mod250"
    $pwOw   = "$pwRoot\Ow"
    New-Item -ItemType Directory -Force -Path $pwGame, "$pwMod\Config", $pwOw | Out-Null
    for ($i = 0; $i -lt 250; $i++) {
        [IO.File]::WriteAllText("$pwMod\Config\item_$i.ini", "[S]`r`nK=$i`r`n", [Text.UTF8Encoding]::new($false))
    }
    $pwStratum = "$pwRoot\prewarm.stratum"
    $pwHotset  = "$pwStratum.hotset.idx"
    $pwLog1    = "$pwRoot\r1.vfs.log"
    $pwLog2    = "$pwRoot\r2.vfs.log"
    [IO.File]::WriteAllText($pwStratum, "[root]`r`nvirtual=$pwGame`r`noverwrite=$pwOw`r`nisolate=0`r`nlayer=$pwMod`r`n", [Text.UTF8Encoding]::new($false))
    $pwScript = "$pwRoot\probe.ps1"
    [IO.File]::WriteAllText($pwScript, @"
`$d = '$pwGame\Config'
`$cnt = (Get-ChildItem `$d).Count
`$ok = 0
for (`$i = 0; `$i -lt 80; `$i++) {
    `$f = "`$d\item_`$i.ini"
    `$null = [IO.File]::GetAttributes(`$f)
    `$s = [IO.File]::OpenRead(`$f)
    `$b = New-Object byte[] 16
    [void]`$s.Read(`$b, 0, 16)
    `$s.Close()
    `$ok++
}
Start-Sleep -Milliseconds 350
Write-Host "PW_OK=`$ok DIR=`$cnt"
"@, [Text.UTF8Encoding]::new($false))
    & "$root\build\StratumRun.exe" --quiet --log $pwLog1 $pwStratum "$root\build\StratumVFS_x64.dll" 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe' -NoProfile -ExecutionPolicy Bypass -File $pwScript | Out-Null
    $hsLines = if (Test-Path $pwHotset) { @(Get-Content $pwHotset | Where-Object { $_ -and -not $_.StartsWith('#') }) } else { @() }
    & "$root\build\StratumRun.exe" --quiet --log $pwLog2 $pwStratum "$root\build\StratumVFS_x64.dll" 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe' -NoProfile -ExecutionPolicy Bypass -File $pwScript | Out-Null
    $log1Raw = if (Test-Path $pwLog1) { [IO.File]::ReadAllText($pwLog1) } else { '' }
    $log2Raw = if (Test-Path $pwLog2) { [IO.File]::ReadAllText($pwLog2) } else { '' }
    $shmAttrOk  = ($log1Raw -match 'shmAttrHits=(\d+)' -and [int]$Matches[1] -ge 80)
    $hotsetOk   = ($hsLines.Count -ge 80)
    $prewarmOk  = ($log2Raw -match '\[STRATUM_PREWARM\] hotset=(\d+) .*warmed=(\d+)' -and [int]$Matches[1] -ge 80 -and [int]$Matches[2] -ge 80)
    if (!($shmAttrOk -and $hotsetOk -and $prewarmOk)) {
        Write-Host "  [E6 DIAG] shmAttrOk=$shmAttrOk hotsetOk=$hotsetOk prewarmOk=$prewarmOk" -ForegroundColor Yellow
        Write-Host "  LOG1: $($log1Raw.Trim())" -ForegroundColor DarkGray
        Write-Host "  LOG2: $($log2Raw.Trim())" -ForegroundColor DarkGray
    }
    Assert-Check ($shmAttrOk -and $hotsetOk -and $prewarmOk) `
        "E6: Turbo VFS v3 verified (SHM v3 0-syscall attr hits, boot_hotset.idx learned $($hsLines.Count) files, Async Hyper-Prewarm warmed from hotset!)"
}
finally {
    if ($uiProc -and -not $uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($null -ne $origUrlContent) { [IO.File]::WriteAllText($urlFile, $origUrlContent, [Text.UTF8Encoding]::new($false)) }
    foreach ($s in $allSlugs) {
        Remove-Item (Join-Path $profRoot "$s.stratum") -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $profRoot $s) -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $sb) { Remove-Item -Recurse -Force $sb -ErrorAction SilentlyContinue }
}

Write-Host "`n=== V1.4.0 MULTI-ENGINE E2E SUMMARY: $pass PASSED, $fail FAILED ===" -ForegroundColor $(if ($fail -eq 0) { 'Green' } else { 'Red' })
if ($fail -ne 0) { exit 1 }
