$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root   = 'D:\StratumWorkspace'
$runExe = "$root\build\StratumRun.exe"
$vfsDll = "$root\build\StratumVFS_x64.dll"
$uiExe  = "$root\build\StratumUI.exe"

$pass = 0; $fail = 0
function Assert-Check([bool]$cond, [string]$msg) {
    if ($cond) { $script:pass++; Write-Host "[PASS] $msg" }
    else       { $script:fail++; Write-Host "[FAIL] $msg" }
}

# C1: 8-locale 100% key parity
$locDir = "$root\ui\web\locales"
$en = Get-Content "$locDir\en.json" -Raw -Encoding UTF8 | ConvertFrom-Json
$enKeys = ($en.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
$allLocOk = $true
foreach ($f in (Get-ChildItem $locDir -Filter '*.json')) {
    $j = Get-Content $f.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $keys = ($j.PSObject.Properties | Where-Object { $_.Name -ne '_meta' } | ForEach-Object { $_.Name }) | Sort-Object
    $miss = $enKeys | Where-Object { $keys -notcontains $_ }
    $ext  = $keys   | Where-Object { $enKeys -notcontains $_ }
    if ($miss.Count -ne 0 -or $ext.Count -ne 0) { $allLocOk = $false; Write-Host "  Mismatch $($f.Name): miss=$miss ext=$ext" }
}
Assert-Check $allLocOk "C1: All 8 locale packs have 100% key parity ($($enKeys.Count) keys each)"

# Setup isolated multi-engine Crash Radar + Save Shield sandbox
$sb = "$root\tests\crash_radar_sandbox"
if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }
$gameDir  = "$sb\FakeGame"
$virtDocs = "$sb\FakeRealDocuments\My Games\Fallout4"
$profDocs = "$sb\ProfileDocuments"
$forkMod  = "$sb\user_fork\My_Faulty_Fork_Plugin"
$baseMod1 = "$sb\mods\Base_RandomMenu"
$baseMod2 = "$sb\mods\Base_ArmorMeshes"
$baseMod3 = "$sb\mods\SSE_Plugin_Pack"
$baseMod4 = "$sb\mods\CP2077_Red4Ext_Tweak"

New-Item -ItemType Directory -Force -Path `
    "$gameDir\Data", "$virtDocs\Saves", "$profDocs\Saves", "$profDocs\F4SE", `
    "$forkMod\F4SE\Plugins", "$baseMod1\F4SE\Plugins", "$baseMod2\meshes\actors", `
    "$baseMod3\SKSE\Plugins", "$baseMod4\red4ext\plugins", "$sb\overwrite\Data", "$sb\overwrite\ForkData" | Out-Null

Set-Content "$profDocs\Saves\MainForkSave.fos" "ORIGINAL_MAIN_FORK_SAVE_INTACT" -NoNewline
Set-Content "$forkMod\F4SE\Plugins\FaultyUserPlugin.dll" "FAKE_USER_FORK_DLL_BYTES_1234" -NoNewline
Set-Content "$baseMod1\F4SE\Plugins\RandomMainMenu.dll" "FAKE_RANDOM_MENU_DLL_BYTES_5678" -NoNewline
Set-Content "$baseMod2\meshes\actors\broken_armor.nif" "FAKE_CORRUPT_NIF_BYTES_9999" -NoNewline
Set-Content "$baseMod3\SKSE\Plugins\SkyrimCustomDLL.dll" "FAKE_SKSE_DLL_BYTES_ABCD" -NoNewline
Set-Content "$baseMod4\red4ext\plugins\CyberTweak.dll" "FAKE_RED4EXT_DLL_BYTES_EF01" -NoNewline

$profDir = "$root\profiles"
New-Item -ItemType Directory -Force -Path $profDir | Out-Null
$tmpProf = "$profDir\crash_radar_test.stratum"
@"
[root]
virtual=$gameDir
overwrite=$sb\overwrite\Root
isolate=0

[root]
virtual=$gameDir\Data
overwrite=$sb\overwrite\Data
fork_overwrite=$sb\overwrite\ForkData
isolate=0
fork_layer=$forkMod
layer=$baseMod1
layer=$baseMod2
layer=$baseMod3
layer=$baseMod4

[root]
virtual=$virtDocs
overwrite=$profDocs
isolate=1
"@ | Set-Content -Path $tmpProf -Encoding UTF8

# C2: Clean Test Mode Save Shield + [STRATUM_SESSION] header in .vfs.log!
$cmdExe = "$env:SystemRoot\System32\cmd.exe"
$batchSave = "$sb\test_save_shield.cmd"
Set-Content $batchSave "@echo off`r`necho OVERWRITTEN_IN_CLEAN_TEST> `"$virtDocs\Saves\MainForkSave.fos`"`r`n"
& $runExe --quiet --wait-tree --clean-base $tmpProf $vfsDll $cmdExe /c "`"$batchSave`""

$origSaveContent = Get-Content "$profDocs\Saves\MainForkSave.fos" -Raw
$shieldSaveExists = Test-Path "${profDocs}_CleanTest\Saves\MainForkSave.fos"
$vfsLogContent = if (Test-Path "$tmpProf.vfs.log") { Get-Content "$tmpProf.vfs.log" -Raw } else { '' }
Assert-Check ($origSaveContent -eq 'ORIGINAL_MAIN_FORK_SAVE_INTACT' -and $shieldSaveExists) "C2: Clean Test Save Shield protected MainForkSave.fos and routed test write to _CleanTest"
Assert-Check ($vfsLogContent -match '\[STRATUM_SESSION\]' -and $vfsLogContent -match 'clean_base=1' -and $vfsLogContent -match 'user_fork_muted_count=1' -and $vfsLogContent -match 'clean_save_shield=1') "C3: .vfs.log recorded structured [STRATUM_SESSION] forensics header"

# Drop a real-style Buffout 4 crash log pointing to User Fork DLL into F4SE logs
@"
Fallout 4 v1.10.163
Buffout 4 v1.28.6

Unhandled exception "EXCEPTION_ACCESS_VIOLATION" at 0x7FF912341A40 FaultyUserPlugin.dll+0x1A40

PROBABLE CALL STACK:
    [0] 0x7FF912341A40 FaultyUserPlugin.dll+0x1A40
    [1] 0x7FF7A0010000 Fallout4.exe+0x0010000
"@ | Set-Content -Path "$profDocs\F4SE\crash-2026-12-01-04-45-00.log" -Encoding UTF8

# Append a StratumVFS 24-frame abort trace referencing RandomMainMenu.dll into .vfs.log
Add-Content -Path "$tmpProf.vfs.log" -Value @"
STRATUM ABORT INTERCEPT (ucrtbase!abort fast-fail)
  #00 ucrtbase.dll+0x7286E
  #01 RandomMainMenu.dll+0x252D6
  #02 Fallout4.exe+0x1B82110
"@

# Launch headless StratumUI server and test ALL 4 modular parsers + 335-mod benchmark attribution!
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
    $pidTest = 'custom-crash_radar_test'

    # C4: GET /api/crashes picks up BOTH StratumVFS Abort + Buffout 4 + Session Forensics!
    $cr = Invoke-RestMethod -Uri "$base/api/crashes?profileId=$pidTest" -Headers $hdr
    $abortF = $cr.findings | Where-Object { $_.parserId -eq 'stratum_abort' } | Select-Object -First 1
    $buffF  = $cr.findings | Where-Object { $_.parserId -eq 'buffout4' } | Select-Object -First 1
    Assert-Check ($cr.status -eq 'CRITICAL' -and $cr.session.cleanBase -eq $true -and $cr.session.cleanSaveShield -eq $true) "C4: GET /api/crashes parsed [STRATUM_SESSION] forensics cleanly"
    Assert-Check ($abortF -and $abortF.culpritModName -eq 'Base_RandomMenu' -and $abortF.culpritIsFork -eq $false -and $abortF.diagnosisCode -eq 'boost_fs_abort' -and $abortF.culpritFileSha256.Length -eq 64) "C5: StratumVFS Abort attributed RandomMainMenu.dll -> Base_RandomMenu + SHA-256 + boost_fs_abort"
    Assert-Check ($buffF -and $buffF.culpritModName -eq 'My_Faulty_Fork_Plugin' -and $buffF.culpritIsFork -eq $true -and $buffF.diagnosisCode -eq 'plugin_dll_crash' -and $buffF.compactReport -match '\[USER FORK\] My_Faulty_Fork_Plugin' -and $buffF.compactReport -match 'CLEAN_BASE=ON') "C6: Buffout4 attributed FaultyUserPlugin.dll -> [USER FORK] My_Faulty_Fork_Plugin + compact bug report!"

    # C7: Asset-level attribution when crash happens inside Fallout4.exe on a broken .nif mesh!
    $meshLog = @"
Fallout 4 v1.10.163
Buffout 4 v1.28.6
Unhandled exception "EXCEPTION_ACCESS_VIOLATION" at 0x7FF7A0100000 Fallout4.exe+0x100000
PROBABLE CALL STACK:
    [0] 0x7FF7A0100000 Fallout4.exe+0x100000
REGISTERS:
    RAX: BSFadeNode Name: "meshes\actors\broken_armor.nif"
"@
    $rMesh = Invoke-RestMethod -Uri "$base/api/crashes/analyze-text" -Method Post -Headers $hdr `
        -Body (@{ profileId = $pidTest; fileName = 'crash-mesh.log'; content = $meshLog } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($rMesh.ok -and $rMesh.finding.culpritModName -eq 'Base_ArmorMeshes' -and $rMesh.finding.diagnosisCode -eq 'mesh_or_skeleton_crash') "C7: Asset attribution mapped broken_armor.nif inside Fallout4.exe crash -> Base_ArmorMeshes!"

    # C8: Modular Crash Logger SSE parser (Skyrim SE)!
    $sseLog = @"
Skyrim SSE v1.6.1170
Crash Logger v1.14.1
Unhandled native exception occurred at 0x7FF855559988 (SkyrimCustomDLL.dll+0x9988)
PROBABLE CALL STACK:
    [0] 0x7FF855559988 SkyrimCustomDLL.dll+0x9988
    [1] 0x7FF700123456 SkyrimSE.exe+0x123456
"@
    $rSse = Invoke-RestMethod -Uri "$base/api/crashes/analyze-text" -Method Post -Headers $hdr `
        -Body (@{ profileId = $pidTest; fileName = 'crash-sse.log'; content = $sseLog } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($rSse.ok -and $rSse.finding.parserId -eq 'crash_logger_sse' -and $rSse.finding.engine -eq 'CreationEngine_SSE' -and $rSse.finding.culpritModName -eq 'SSE_Plugin_Pack') "C8: Crash Logger SSE parser attributed SkyrimCustomDLL.dll -> SSE_Plugin_Pack!"

    # C9: Modular RED4ext parser (Cyberpunk 2077)!
    $cpLog = @"
Error reason: Unhandled exception (EXCEPTION_ACCESS_VIOLATION)
RED4ext v1.25.0 | Cyberpunk2077.exe
Faulting module: CyberTweak.dll+0x4040
"@
    $rCp = Invoke-RestMethod -Uri "$base/api/crashes/analyze-text" -Method Post -Headers $hdr `
        -Body (@{ profileId = $pidTest; fileName = 'red4ext-crash.log'; content = $cpLog } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($rCp.ok -and $rCp.finding.parserId -eq 'red4ext' -and $rCp.finding.engine -eq 'REDengine_CP2077' -and $rCp.finding.culpritModName -eq 'CP2077_Red4Ext_Tweak' -and $rCp.finding.diagnosisCode -eq 'red4ext_plugin_crash') "C9: RED4ext parser attributed CyberTweak.dll -> CP2077_Red4Ext_Tweak!"

    # C10: LIVE REAL 335-MOD BENCHMARK ATTRIBUTION PROOF!
    $realAbort = @"
STRATUM ABORT INTERCEPT (ucrtbase!abort)
  #00 ucrtbase.dll+0x7286E
  #01 RandomMainMenu.dll+0x252D6
  #02 Fallout4.exe+0x1B82110
"@
    $rReal = Invoke-RestMethod -Uri "$base/api/crashes/analyze-text" -Method Post -Headers $hdr `
        -Body (@{ profileId = 'heavy-335'; fileName = 'fo4_heavy.stratum.vfs.log'; content = $realAbort } | ConvertTo-Json) -ContentType 'application/json'
    Assert-Check ($rReal.ok -and $rReal.finding.culpritModIndex -ge 0 -and $rReal.finding.culpritModName -match 'Menu|Random' -and $rReal.finding.culpritFileSha256.Length -eq 64) `
        "C10: REAL 335-MOD PROOF — RandomMainMenu.dll attributed to '$($rReal.finding.culpritModName)' (#$($rReal.finding.culpritPriority), SHA256=$($rReal.finding.culpritFileSha256.Substring(0,12))...)"
} finally {
    Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue
    if (Test-Path $urlFile) { Remove-Item $urlFile -Force -ErrorAction SilentlyContinue }
    if (Test-Path $tmpProf) { Remove-Item $tmpProf -Force -ErrorAction SilentlyContinue }
    if (Test-Path "$tmpProf.vfs.log") { Remove-Item "$tmpProf.vfs.log" -Force -ErrorAction SilentlyContinue }
}

Write-Host "`n=== CRASH RADAR v2 + SAVE SHIELD E2E SUITE: PASS=$pass FAIL=$fail ==="
if ($fail -gt 0) { exit 1 }
