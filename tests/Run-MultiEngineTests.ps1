$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = 'D:\StratumWorkspace'
$uiExe   = "$root\build\StratumUI.exe"
$runExe  = "$root\build\StratumRun.exe"
$vfsDll  = "$root\build\StratumVFS_x64.dll"
$urlFile = "$root\ui\server_url.txt"
$sandbox = "$root\tests\multi_engine_sandbox"

$passCount = 0
$failCount = 0
function Assert-Check($id, $cond, $msg) {
    if ($cond) {
        Write-Host ("[PASS] {0}: {1}" -f $id, $msg) -ForegroundColor Green
        $script:passCount++
    } else {
        Write-Host ("[FAIL] {0}: {1}" -f $id, $msg) -ForegroundColor Red
        $script:failCount++
    }
}

# Cleanup helper
function Cleanup-Sandbox {
    foreach ($slug in @('cp77_e2e_test', 'sse_e2e_test', 'bg3_e2e_test')) {
        Remove-Item "$root\profiles\$slug.stratum" -Force -ErrorAction SilentlyContinue
        Remove-Item "$root\profiles\$slug.stratum.vfs.log" -Force -ErrorAction SilentlyContinue
        Remove-Item "$root\profiles\$slug" -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $sandbox) { Remove-Item $sandbox -Recurse -Force -ErrorAction SilentlyContinue }
}
Cleanup-Sandbox

Write-Host '=== STRATUM Module #3: Multi-Engine Adapter & Auto-Discovery E2E Suite ===' -ForegroundColor Cyan

# M1: 8-Locale Key Parity
$locDir = "$root\ui\web\locales"
$enObj = ([System.IO.File]::ReadAllText("$locDir\en.json", [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
$enKeys = @($enObj.PSObject.Properties.Name | Sort-Object)
$allParity = $true
$locFiles = Get-ChildItem "$locDir\*.json"
foreach ($lf in $locFiles) {
    $o = ([System.IO.File]::ReadAllText($lf.FullName, [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
    $ks = @($o.PSObject.Properties.Name | Sort-Object)
    if (($ks -join '|') -ne ($enKeys -join '|')) {
        $allParity = $false
        Write-Host ("  Locale mismatch: {0} ({1} vs {2})" -f $lf.Name, $ks.Count, $enKeys.Count) -ForegroundColor Yellow
    }
}
Assert-Check 'M1' ($locFiles.Count -ge 8 -and $allParity -and ($enKeys -contains 'engines.title') -and ($enKeys -contains 'nav.engines')) ("All $($locFiles.Count) locales 100% key parity ($($enKeys.Count) keys each)")

# Start StratumUI --server-only
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
try {
    $deadline = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile)) { throw "StratumUI --server-only did not write $urlFile" }
    $fullUrl = (Get-Content $urlFile -Raw).Trim()
    $uri = [Uri]$fullUrl
    $baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $token = ($uri.Query -replace '^\?token=', '')
    $hdrs = @{ 'X-Stratum-Token' = $token }

    function Api-Get($path) {
        return Invoke-RestMethod -Uri "$baseUrl$path" -Headers $hdrs -Method Get
    }
    function Api-Post($path, $obj) {
        $json = $obj | ConvertTo-Json -Depth 6
        return Invoke-RestMethod -Uri "$baseUrl$path" -Headers $hdrs -Method Post -ContentType 'application/json; charset=utf-8' -Body ([System.Text.Encoding]::UTF8.GetBytes($json))
    }

    # M2: Real PC Steam Auto-Discovery (Catalog v2: 59+ games across 12 archetypes, real Fallout 4 detected!)
    $engLive = Api-Get '/api/engines'
    $fo4Live = $engLive.engines | Where-Object { $_.engineId -eq 'fallout4' } | Select-Object -First 1
    Assert-Check 'M2a' ($engLive.totalCount -ge 50 -and $engLive.flagshipCount -ge 4 -and $engLive.catalogCount -ge 45) ("Registry loaded $($engLive.totalCount) engines ($($engLive.flagshipCount) native flagships + $($engLive.catalogCount) Catalog JSON)")
    Assert-Check 'M2b' ($fo4Live.detected -eq $true -and $fo4Live.storefront -eq 'Steam' -and $fo4Live.exeVersion.Length -gt 0) ("Real PC Fallout 4 detected via Steam: v$($fo4Live.exeVersion), F4SE=$($fo4Live.scriptExtenderFound), dir=$($fo4Live.installDir)")

    # M3: Multi-Drive Synthetic Steam libraryfolders.vdf + .acf Auto-Discovery
    $steam1 = "$sandbox\SteamMain"
    $steam2 = "$sandbox\SteamLibD"
    $sseDir = "$steam1\steamapps\common\Skyrim Special Edition"
    $cpDir  = "$steam2\steamapps\common\Cyberpunk 2077"
    $bg3Dir = "$steam2\steamapps\common\Baldurs Gate 3"
    $sfDir  = "$steam1\steamapps\common\Starfield"
    $st2Dir = "$steam2\steamapps\common\S.T.A.L.K.E.R. 2 Heart of Chornobyl"

    foreach ($d in @(
        "$steam1\steamapps", "$steam2\steamapps",
        $sseDir, "$sseDir\Data",
        "$cpDir\bin\x64", "$cpDir\red4ext", "$cpDir\archive\pc\mod",
        "$bg3Dir\bin",
        $sfDir, "$sfDir\Data",
        "$st2Dir\Stalker2\Binaries\Win64"
    )) { New-Item -ItemType Directory -Force -Path $d | Out-Null }

    $vdfPath1 = $steam1.Replace('\', '\\')
    $vdfPath2 = $steam2.Replace('\', '\\')
    @"
"libraryfolders"
{
    "0"
    {
        "path"		"$vdfPath1"
    }
    "1"
    {
        "path"		"$vdfPath2"
    }
}
"@ | Set-Content -Encoding UTF8 "$steam1\steamapps\libraryfolders.vdf"

    function Write-Acf($path, $appId, $installDir) {
        @"
"AppState"
{
	"appid"		"$appId"
	"installdir"		"$installDir"
}
"@ | Set-Content -Encoding ASCII $path
    }
    Write-Acf "$steam1\steamapps\appmanifest_489830.acf"  '489830'  'Skyrim Special Edition'
    Write-Acf "$steam2\steamapps\appmanifest_1091500.acf" '1091500' 'Cyberpunk 2077'
    Write-Acf "$steam2\steamapps\appmanifest_1086940.acf" '1086940' 'Baldurs Gate 3'
    Write-Acf "$steam1\steamapps\appmanifest_1716740.acf" '1716740' 'Starfield'
    Write-Acf "$steam2\steamapps\appmanifest_1643320.acf" '1643320' 'S.T.A.L.K.E.R. 2 Heart of Chornobyl'

    # Drop stub binaries + script extenders
    'stub' | Set-Content "$sseDir\SkyrimSE.exe"
    'stub' | Set-Content "$sseDir\skse64_loader.exe"
    'stub' | Set-Content "$cpDir\bin\x64\Cyberpunk2077.exe"
    'stub' | Set-Content "$cpDir\red4ext\RED4ext.dll"
    'stub' | Set-Content "$bg3Dir\bin\bg3_dx11.exe"
    'stub' | Set-Content "$bg3Dir\bin\DWrite.dll"
    'stub' | Set-Content "$sfDir\Starfield.exe"
    'stub' | Set-Content "$sfDir\sfse_loader.exe"
    'stub' | Set-Content "$st2Dir\Stalker2\Binaries\Win64\Stalker2-Win64-Shipping.exe"

    $encSteam = [Uri]::EscapeDataString($steam1)
    $engSyn = Api-Get "/api/engines?steamRoot=$encSteam"
    $detIds = @($engSyn.engines | Where-Object { $_.detected -eq $true } | ForEach-Object { $_.engineId })
    $cpInfo  = $engSyn.engines | Where-Object { $_.engineId -eq 'cyberpunk2077' } | Select-Object -First 1
    $sseInfo = $engSyn.engines | Where-Object { $_.engineId -eq 'skyrimse' }      | Select-Object -First 1
    $bg3Info = $engSyn.engines | Where-Object { $_.engineId -eq 'bg3' }           | Select-Object -First 1
    $sfInfo  = $engSyn.engines | Where-Object { $_.engineId -eq 'starfield' }     | Select-Object -First 1
    $st2Info = $engSyn.engines | Where-Object { $_.engineId -eq 'stalker2' }      | Select-Object -First 1
    Assert-Check 'M3' ($engSyn.detectedCount -eq 5 -and $cpInfo.scriptExtenderFound -and $sseInfo.scriptExtenderFound -and $bg3Info.scriptExtenderFound -and $sfInfo.scriptExtenderFound -and $st2Info.detected) ("Multi-drive Steam VDF discovered all 5 games across 2 libraries: $($detIds -join ', ')")

    # M4: Create Isolated Profiles via API (Cyberpunk 2077, Skyrim SE, BG3) + Invalid Dir Rejection
    $cpProf  = Api-Post '/api/engines/create-profile' @{ engineId = 'cyberpunk2077'; gameDir = $cpDir;  profileName = 'cp77_e2e_test' }
    $sseProf = Api-Post '/api/engines/create-profile' @{ engineId = 'skyrimse';      gameDir = $sseDir; profileName = 'sse_e2e_test' }
    $bg3Prof = Api-Post '/api/engines/create-profile' @{ engineId = 'bg3';           gameDir = $bg3Dir; profileName = 'bg3_e2e_test' }
    $badRejected = $false
    try {
        Api-Post '/api/engines/create-profile' @{ engineId = 'cyberpunk2077'; gameDir = $sseDir; profileName = 'bad_dir_test' } | Out-Null
    } catch { $badRejected = $true }

    $profs = (Api-Get '/api/profiles').profiles
    $cpEntry  = $profs | Where-Object { $_.id -eq 'custom-cp77_e2e_test' } | Select-Object -First 1
    $sseEntry = $profs | Where-Object { $_.id -eq 'custom-sse_e2e_test' }  | Select-Object -First 1
    Assert-Check 'M4a' ($cpProf.ok -and $sseProf.ok -and $bg3Prof.ok -and $badRejected) ("Created 3 multi-engine isolated profiles & rejected mismatched game directory")
    Assert-Check 'M4b' ($cpEntry.engineId -eq 'cyberpunk2077' -and $cpEntry.engineFamily -eq 'REDengine 4' -and $cpEntry.dataDir -eq $cpDir -and $sseEntry.engineId -eq 'skyrimse' -and $sseEntry.dataDir.EndsWith('\Data')) ("Profile discovery resolved REDengine 4 Game-Root mount & Creation Engine \Data mount")

    # M5: Mount Base Pack + User Fork layers into Root-Mounted Cyberpunk 2077 & verify conflict matrix + RED4ext DLL detection
    $cpBaseMod = "$sandbox\ModsCP77\Base_NightCity_Lighting"
    $cpForkMod = "$sandbox\ModsCP77\Fork_Custom_Neon_LUT"
    New-Item -ItemType Directory -Force -Path "$cpBaseMod\archive\pc\mod", "$cpBaseMod\red4ext\plugins", "$cpBaseMod\r6\scripts" | Out-Null
    New-Item -ItemType Directory -Force -Path "$cpForkMod\archive\pc\mod" | Out-Null
    'BASE_CP77_ARCHIVE_V1' | Set-Content -NoNewline "$cpBaseMod\archive\pc\mod\nightcity_lighting.archive"
    'BASE_RED4EXT_DLL'     | Set-Content -NoNewline "$cpBaseMod\red4ext\plugins\cyber_tweak.dll"
    'BASE_REDSCRIPT'       | Set-Content -NoNewline "$cpBaseMod\r6\scripts\hud_fix.reds"
    'FORK_CP77_ARCHIVE_V2' | Set-Content -NoNewline "$cpForkMod\archive\pc\mod\nightcity_lighting.archive"

    # Add Base first (then demote to Base zone), then add Fork on top!
    Api-Post '/api/fork/add' @{ profileId = 'custom-cp77_e2e_test'; sourcePath = $cpBaseMod; copyIntoFork = $false } | Out-Null
    Api-Post '/api/fork/toggle-zone' @{ profileId = 'custom-cp77_e2e_test'; index = 0 } | Out-Null
    Api-Post '/api/fork/add' @{ profileId = 'custom-cp77_e2e_test'; sourcePath = $cpForkMod; copyIntoFork = $false } | Out-Null

    $cpLayers = Api-Get '/api/layers?profileId=custom-cp77_e2e_test&refresh=1'
    Assert-Check 'M5' ($cpLayers.engineId -eq 'cyberpunk2077' -and $cpLayers.totalMods -eq 2 -and $cpLayers.forkModCount -eq 1 -and $cpLayers.totalConflicts -eq 1 -and $cpLayers.f4seDllCount -eq 1 -and $cpLayers.pluginCount -ge 1) ("Cyberpunk 2077 layer scan: 2 mods (1 Fork overriding Base), 1 .archive conflict, 1 RED4ext DLL detected")

    # M6: LIVE Non-Bethesda StratumRun + StratumVFS Proof on Cyberpunk 2077 Game Root!
    $probeBat = "$sandbox\cp77_vfs_probe.cmd"
    $outTxt   = "$sandbox\cp77_vfs_out.txt"
    @"
@echo off
type "$cpDir\archive\pc\mod\nightcity_lighting.archive" > "$outTxt"
echo. >> "$outTxt"
if exist "$cpDir\red4ext\plugins\cyber_tweak.dll" (echo RED4EXT_VISIBLE >> "$outTxt") else (echo RED4EXT_MISSING >> "$outTxt")
echo RUNTIME_WRITE_PROOF > "$cpDir\archive\pc\mod\runtime_cache.bin"
"@ | Set-Content -Encoding ASCII $probeBat

    $cmdExe = "$env:SystemRoot\System32\cmd.exe"
    $cpStratum = "$root\profiles\cp77_e2e_test.stratum"
    $proc = Start-Process -FilePath $runExe -ArgumentList @('--quiet', $cpStratum, $vfsDll, $cmdExe, '/c', $probeBat) -Wait -PassThru -NoNewWindow
    $probeOut = if (Test-Path $outTxt) { (Get-Content $outTxt -Raw) } else { '' }
    $leakedToGame = Test-Path "$cpDir\archive\pc\mod\runtime_cache.bin"
    $cowForkFile  = "$root\profiles\cp77_e2e_test\overwrite\ForkData\archive\pc\mod\runtime_cache.bin"
    $cowRootFile  = "$root\profiles\cp77_e2e_test\overwrite\Root\archive\pc\mod\runtime_cache.bin"
    $cowCaptured  = (Test-Path $cowForkFile) -or (Test-Path $cowRootFile)
    Assert-Check 'M6a' ($proc.ExitCode -eq 0 -and $probeOut -match 'FORK_CP77_ARCHIVE_V2' -and $probeOut -match 'RED4EXT_VISIBLE') ("LIVE REDengine 4 VFS proof: Game Root saw User Fork .archive override + RED4ext DLL via StratumVFS!")
    Assert-Check 'M6b' ((-not $leakedToGame) -and $cowCaptured) ("Copy-on-Write isolation: 0 bytes leaked into fake Cyberpunk 2077 folder, write redirected to Overwrite!")

    # M7: Native Multi-Engine Load Order Read/Write (Bethesda plugins.txt + REDengine modlist.txt + BG3 modsettings.lsx)
    $sseWrite = Api-Post '/api/load-order' @{
        profileId = 'custom-sse_e2e_test'
        entries = @(
            @{ name = 'Unofficial Skyrim Special Edition Patch.esp'; enabled = $true },
            @{ name = 'SkyUI_SE.esp'; enabled = $true },
            @{ name = 'DisabledPlugin.esp'; enabled = $false }
        )
    }
    $sseRead = Api-Get '/api/load-order?profileId=custom-sse_e2e_test'
    $sseRaw  = Get-Content $sseRead.path -Raw

    $cpWrite = Api-Post '/api/load-order' @{
        profileId = 'custom-cp77_e2e_test'
        entries = @(
            @{ name = 'nightcity_lighting.archive'; enabled = $true },
            @{ name = 'old_weather.archive'; enabled = $false }
        )
    }
    $cpRead = Api-Get '/api/load-order?profileId=custom-cp77_e2e_test'

    $bg3Write = Api-Post '/api/load-order' @{
        profileId = 'custom-bg3_e2e_test'
        entries = @(
            @{ name = 'GustavDev'; enabled = $true },
            @{ name = 'ImprovedUI'; enabled = $true }
        )
    }
    $bg3Read = Api-Get '/api/load-order?profileId=custom-bg3_e2e_test'
    $bg3Raw  = Get-Content $bg3Read.path -Raw

    Assert-Check 'M7a' ($sseWrite.ok -and $sseRead.format -eq 'bethesda_plugins_txt' -and $sseRead.entries.Count -eq 3 -and $sseRead.entries[0].enabled -eq $true -and $sseRead.entries[2].enabled -eq $false -and $sseRaw -match '\*SkyUI_SE\.esp') ("Skyrim SE plugins.txt round-trip (* prefix + disabled entries)")
    Assert-Check 'M7b' ($cpWrite.ok -and $cpRead.format -eq 'redengine_modlist' -and $cpRead.entries.Count -eq 2 -and $cpRead.entries[0].name -eq 'nightcity_lighting.archive' -and $cpRead.entries[1].enabled -eq $false) ("Cyberpunk 2077 REDengine archive\pc\mod\modlist.txt round-trip")
    Assert-Check 'M7c' ($bg3Write.ok -and $bg3Read.format -eq 'bg3_modsettings_lsx' -and $bg3Read.entries.Count -eq 2 -and $bg3Raw -match 'ImprovedUI' -and $bg3Raw -match 'ModuleShortDesc') ("Baldur's Gate 3 modsettings.lsx XML round-trip")

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    Cleanup-Sandbox
}

Write-Host ''
$sumColor = if ($failCount -eq 0) { 'Green' } else { 'Red' }
Write-Host ("=== SUMMARY: {0} PASS / {1} FAIL ===" -f $passCount, $failCount) -ForegroundColor $sumColor
if ($failCount -ne 0) { exit 1 }
