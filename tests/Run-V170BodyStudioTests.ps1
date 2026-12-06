# STRATUM v1.7.0 "BODY STUDIO" — Portable E2E Test Suite
# Tests:
#  T1: Static UI, CSS, app.js syntax, zero bad esc() calls, 8-locale 100% key parity
#  T2: Live HTTP /api/bodystudio/inspect on isolated sandbox Fallout 4 profile:
#      - Auto-discovers BodySlide.exe inside profile mods
#      - Parses SliderPresets/*.xml with Bust/Waist/Hips silhouette bars & Zeroed flag
#      - Parses SliderGroups/*.xml & SliderSets/*.osp with mod ownership & isBody tag
#      - Auto-detects BodyGen mod (F4SE\Plugins\F4EE\BodyGen) and recommends Zeroed Sliders
#  T3: Live HTTP /api/bodystudio/build (using a real compiled mock BodySlide.exe stub):
#      - Generates native <Config><TargetGame>3</TargetGame>...</Config> overlay without touching original mod Config.xml
#      - Generates _bs_session.stratum with virtualized BodySlide [root] merging active mod layers
#      - Produces .nif + .tri files into mods_generated\BodySlide_Output\ + .stratum_bodyslide_meta.json
#      - Auto-mounts BodySlide_Output as fork_layer= in profile .stratum
#  T4: Live HTTP /api/bodystudio/clear removes layer from .stratum and deletes BodySlide_Output cleanly
#  T5: Non-BodySlide engine (e.g. cyberpunk2077) returns supported=false cleanly without errors

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$pass = 0
$fail = 0

function Assert-BS([bool]$cond, [string]$msg) {
    if ($cond) {
        Write-Host "[PASS] $msg" -ForegroundColor Green
        $script:pass++
    } else {
        Write-Host "[FAIL] $msg" -ForegroundColor Red
        $script:fail++
    }
}

Write-Host '=== STRATUM v1.7.0 "BODY STUDIO" E2E SUITE ===' -ForegroundColor Cyan

# --- T1: Static UI, JS & 8-Locale Parity ---
$idx = Get-Content -LiteralPath "$root\ui\web\index.html" -Raw -Encoding UTF8
$css = Get-Content -LiteralPath "$root\ui\web\styles.css" -Raw -Encoding UTF8
$js  = Get-Content -LiteralPath "$root\ui\web\app.js" -Raw -Encoding UTF8

Assert-BS ($idx -match 'id="archBodyStudioBtn"' -and $idx -match 'id="playerBodyStudioBtn"' -and $idx -match 'id="bodyStudioModal"') "T1a: index.html has ribbon, dock buttons and #bodyStudioModal"
Assert-BS ($idx -match 'styles\.css\?v=(1[7-9]\d|[2-9]\d\d)' -and $idx -match 'app\.js\?v=(1[7-9]\d|[2-9]\d\d)') "T1b: index.html cache-buster bumped to v>=170"
Assert-BS ($css -match '#bodyStudioModal\s*\{[^}]*position:\s*fixed' -and $css -match '\.bs-modal-panel' -and $css -match '\.bs-preset-card' -and $css -match '\.ribbon-rose') "T1c: styles.css defines fixed #bodyStudioModal overlay and Body Studio styles"
Assert-BS ($js -match 'function openBodyStudioModal' -and $js -match '/api/bodystudio/inspect' -and $js -match '/api/bodystudio/build' -and $js -match '/api/bodystudio/open-gui') "T1d: app.js wires all Body Studio endpoints"

$badEsc = Select-String -Path "$root\ui\web\app.js" -Pattern '(?<![A-Za-z0-9_])esc\('
Assert-BS (-not $badEsc) "T1e: app.js has ZERO undefined esc() calls (strictly escHtml)"

$nodeExe = 'C:\Program Files\nodejs\node.exe'
if (Test-Path $nodeExe) {
    & $nodeExe --check "$root\ui\web\app.js" 2>&1 | Out-Null
    Assert-BS ($LASTEXITCODE -eq 0) "T1f: node --check ui/web/app.js syntax valid"
} else {
    Assert-BS $true "T1f: node not found (skipped syntax check)"
}

$locFiles = Get-ChildItem "$root\ui\web\locales" -Filter '*.json'
$ruKeys = (Get-Content "$root\ui\web\locales\ru.json" -Raw -Encoding UTF8 | ConvertFrom-Json).PSObject.Properties.Name | Sort-Object
$parityOk = ($locFiles.Count -ge 9) -and ($ruKeys -contains 'bodyStudio.title') -and ($ruKeys -contains 'arch.ribbon.bodyStudio')
foreach ($lf in $locFiles) {
    $ks = (Get-Content $lf.FullName -Raw -Encoding UTF8 | ConvertFrom-Json).PSObject.Properties.Name | Sort-Object
    if (Compare-Object $ruKeys $ks) { $parityOk = $false }
}
Assert-BS $parityOk "T1g: All $($locFiles.Count) locales have 100% key parity including Body Studio keys ($($ruKeys.Count) keys)"

# --- T2..T5: Live Backend E2E inside Isolated Temporary Workspace ---
$tmpWs = Join-Path $env:TEMP ("stratum_v170_bs_e2e_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$uiProc = $null
try {
    New-Item -ItemType Directory -Force -Path "$tmpWs\profiles\bs_fo4_test\mods\BodySlide\Tools\BodySlide",
                                            "$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod\Tools\BodySlide\SliderPresets",
                                            "$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod\Tools\BodySlide\SliderGroups",
                                            "$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod\Tools\BodySlide\SliderSets",
                                            "$tmpWs\profiles\bs_fo4_test\mods\Dress_Mod\Tools\BodySlide\SliderSets",
                                            "$tmpWs\profiles\bs_fo4_test\mods\Randomizer_BodyGen\F4SE\Plugins\F4EE\BodyGen\Fallout4.esm",
                                            "$tmpWs\profiles\bs_fo4_test\overwrite\data",
                                            "$tmpWs\profiles\bs_cp_test\overwrite\data",
                                            "$tmpWs\fake_fo4\Data",
                                            "$tmpWs\fake_cp",
                                            "$tmpWs\ui\web",
                                            "$tmpWs\engines",
                                            "$tmpWs\build" | Out-Null

    Copy-Item -Recurse -Force "$root\ui\web\*" "$tmpWs\ui\web\"
    Copy-Item -Recurse -Force "$root\engines\*" "$tmpWs\engines\"
    Copy-Item -Force "$root\build\StratumUI.exe" "$tmpWs\build\"
    Copy-Item -Force "$root\build\StratumRun.exe" "$tmpWs\build\"
    Copy-Item -Force "$root\build\StratumVFS_x64.dll" "$tmpWs\build\"

    # Compile a tiny native mock BodySlide.exe that parses -t <outDir> -tri and writes FemaleBody.nif + FemaleBody.tri
    $mockCpp = @'
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <string>
namespace fs = std::filesystem;
int wmain(int argc, wchar_t** argv) {
    std::wstring target;
    bool tri = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if ((a == L"-t" || a == L"--targetdir") && i + 1 < argc) target = argv[++i];
        else if (a == L"-tri" || a == L"--trimorphs") tri = true;
    }
    if (target.empty()) return 2;
    fs::path meshDir = fs::path(target) / L"Meshes" / L"Actors" / L"Character" / L"CharacterAssets";
    fs::create_directories(meshDir);
    { std::ofstream f(meshDir / L"FemaleBody.nif", std::ios::binary); f << "MOCK_NIF_V170"; }
    if (tri) { std::ofstream f(meshDir / L"FemaleBody.tri", std::ios::binary); f << "MOCK_TRI_V170"; }
    return 0;
}
'@
    $mockSrc = Join-Path $tmpWs 'mock_bs.cpp'
    $mockExe = "$tmpWs\profiles\bs_fo4_test\mods\BodySlide\Tools\BodySlide\BodySlide.exe"
    [System.IO.File]::WriteAllText($mockSrc, $mockCpp, [System.Text.UTF8Encoding]::new($false))
    $cc = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-clang++.exe'
    & $cc -municode -std=c++20 -O2 -static-libgcc -static-libstdc++ $mockSrc -o $mockExe
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile mock BodySlide.exe" }

    # Original untouched Config.xml in mod (TargetGame=-1)
    $origCfgPath = "$tmpWs\profiles\bs_fo4_test\mods\BodySlide\Tools\BodySlide\Config.xml"
    [System.IO.File]::WriteAllText($origCfgPath, "<Config><TargetGame>-1</TargetGame></Config>", [System.Text.UTF8Encoding]::new($false))

    # Sample presets, groups, outfits, BodyGen
    $presetsXml = @'
<?xml version="1.0" encoding="UTF-8"?>
<SliderPresets>
    <Preset name="CBBE Curvy" set="CBBE Body">
        <Group name="CBBE" />
        <SetSlider name="Breasts" size="big" value="40" />
        <SetSlider name="Waist" size="big" value="35" />
        <SetSlider name="Butt" size="big" value="45" />
    </Preset>
    <Preset name="CBBE Zeroed Sliders" set="CBBE Body">
        <Group name="CBBE" />
        <SetSlider name="Breasts" size="big" value="0" />
    </Preset>
</SliderPresets>
'@
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod\Tools\BodySlide\SliderPresets\CBBE.xml", $presetsXml, [System.Text.UTF8Encoding]::new($false))

    $groupsXml = @'
<SliderGroups>
    <Group name="CBBE Bodies"><Member name="CBBE Body" /></Group>
    <Group name="CBBE Outfits"><Member name="Prewar Dress" /></Group>
</SliderGroups>
'@
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod\Tools\BodySlide\SliderGroups\CBBE.xml", $groupsXml, [System.Text.UTF8Encoding]::new($false))

    $ospBody = @'
<SliderSetInfo version="1">
    <SliderSet name="CBBE Body">
        <OutputPath>meshes\actors\character\characterassets</OutputPath>
        <OutputFile>FemaleBody</OutputFile>
    </SliderSet>
</SliderSetInfo>
'@
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod\Tools\BodySlide\SliderSets\CBBEBody.osp", $ospBody, [System.Text.UTF8Encoding]::new($false))

    $ospDress = @'
<SliderSetInfo version="1">
    <SliderSet name="Prewar Dress">
        <OutputPath>meshes\clothes\prewardress</OutputPath>
        <OutputFile>PrewarDress</OutputFile>
    </SliderSet>
</SliderSetInfo>
'@
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test\mods\Dress_Mod\Tools\BodySlide\SliderSets\PrewarDress.osp", $ospDress, [System.Text.UTF8Encoding]::new($false))
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test\mods\Randomizer_BodyGen\F4SE\Plugins\F4EE\BodyGen\Fallout4.esm\morphs.ini", "Fallout4.esm|7=CBBE Curvy", [System.Text.UTF8Encoding]::new($false))

    # Write FO4 + CP2077 sandbox profiles
    $fo4Meta = @{ id = 'bs_fo4_test'; name = 'BS FO4 Sandbox'; engineId = 'fallout4'; gameDir = "$tmpWs\fake_fo4"; dataDir = "$tmpWs\fake_fo4\Data" } | ConvertTo-Json
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test\profile.meta.json", $fo4Meta, [System.Text.UTF8Encoding]::new($false))
    $fo4Stratum = @"
# engine=fallout4
[root]
virtual=$tmpWs\fake_fo4\Data
overwrite=$tmpWs\profiles\bs_fo4_test\overwrite\data
isolate=0
layer=$tmpWs\profiles\bs_fo4_test\mods\Randomizer_BodyGen
layer=$tmpWs\profiles\bs_fo4_test\mods\Dress_Mod
layer=$tmpWs\profiles\bs_fo4_test\mods\CBBE_Mod
layer=$tmpWs\profiles\bs_fo4_test\mods\BodySlide
"@
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_fo4_test.stratum", $fo4Stratum, [System.Text.UTF8Encoding]::new($false))

    $cpMeta = @{ id = 'bs_cp_test'; name = 'BS CP2077 Sandbox'; engineId = 'cyberpunk2077'; gameDir = "$tmpWs\fake_cp"; dataDir = "$tmpWs\fake_cp" } | ConvertTo-Json
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_cp_test\profile.meta.json", $cpMeta, [System.Text.UTF8Encoding]::new($false))
    $cpStratum = @"
# engine=cyberpunk2077
[root]
virtual=$tmpWs\fake_cp
overwrite=$tmpWs\profiles\bs_cp_test\overwrite\data
isolate=0
"@
    [System.IO.File]::WriteAllText("$tmpWs\profiles\bs_cp_test.stratum", $cpStratum, [System.Text.UTF8Encoding]::new($false))

    # Start StratumUI.exe in headless server mode (workspace auto-detected as parent of build\)
    $srvUrlFile = "$tmpWs\ui\server_url.txt"
    if (Test-Path $srvUrlFile) { Remove-Item $srvUrlFile -Force }
    $uiProc = Start-Process -FilePath "$tmpWs\build\StratumUI.exe" `
        -ArgumentList '--server-only' `
        -PassThru -WindowStyle Hidden

    $ready = $false
    $base = ''
    $hdrs = @{}
    for ($i = 0; $i -lt 40; $i++) {
        if (Test-Path $srvUrlFile) {
            $rawUrl = (Get-Content -LiteralPath $srvUrlFile -Raw -ErrorAction SilentlyContinue)
            if ($rawUrl -and $rawUrl.Trim().StartsWith('http')) {
                $uri = [Uri]($rawUrl.Trim())
                $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
                $hdrs = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }
                try {
                    $ping = Invoke-RestMethod -Uri "$base/api/profiles" -Headers $hdrs -TimeoutSec 2
                    if ($null -ne $ping.profiles) { $ready = $true; break }
                } catch {}
            }
        }
        Start-Sleep -Milliseconds 200
    }
    Assert-BS $ready "T2a: Headless StratumUI server started cleanly ($base)"

    # T2: Inspect FO4 sandbox profile
    $ins = Invoke-RestMethod -Uri "$base/api/bodystudio/inspect?profileId=custom-bs_fo4_test" -Headers $hdrs
    Assert-BS ($ins.ok -and $ins.supported -and $ins.targetGameCode -eq 3 -and $ins.bodySlideFound) "T2b: Inspect detects FO4 (TargetGame=3) and auto-finds BodySlide.exe"
    Assert-BS ($ins.bodyGenDetected -and $ins.bodyGenModName -eq 'Randomizer_BodyGen' -and $ins.recommendedPreset -eq 'CBBE Zeroed Sliders') "T2c: Inspect detects BodyGen mod & recommends CBBE Zeroed Sliders"
    $curvy = $ins.presets | Where-Object { $_.name -eq 'CBBE Curvy' } | Select-Object -First 1
    $zeroed = $ins.presets | Where-Object { $_.name -eq 'CBBE Zeroed Sliders' } | Select-Object -First 1
    Assert-BS ($ins.presets.Count -eq 2 -and $zeroed.isZeroed -and $curvy.bust -gt 55 -and $curvy.hips -gt 55) "T2d: Presets parsed with Bust/Waist/Hips silhouette bars & isZeroed flag"
    $bodyOutfit = $ins.outfits | Where-Object { $_.name -eq 'CBBE Body' } | Select-Object -First 1
    $dressOutfit = $ins.outfits | Where-Object { $_.name -eq 'Prewar Dress' } | Select-Object -First 1
    Assert-BS ($ins.outfits.Count -eq 2 -and $bodyOutfit.isBody -and -not $dressOutfit.isBody -and $dressOutfit.modName -eq 'Dress_Mod') "T2e: Outfits parsed with modName, groups & isBody classification"

    # T3: Run /api/bodystudio/build (directExeNoVfs=true so stub runs cleanly in 50ms)
    $buildBody = @{
        profileId      = 'custom-bs_fo4_test'
        presetName     = 'CBBE Zeroed Sliders'
        mode           = 'outfits'
        outfits        = @('CBBE Body', 'Prewar Dress')
        buildMorphs    = $true
        cleanOutput    = $true
        directExeNoVfs = $true
    } | ConvertTo-Json -Depth 5
    $startResp = Invoke-RestMethod -Method Post -Uri "$base/api/bodystudio/build" -Headers $hdrs -ContentType 'application/json' -Body $buildBody
    Assert-BS ($startResp.ok -and $startResp.started) "T3a: POST /api/bodystudio/build accepted and started"

    $st = $null
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 150
        $st = Invoke-RestMethod -Uri "$base/api/bodystudio/status" -Headers $hdrs
        if (-not $st.running -and $st.done) { break }
    }
    Assert-BS ($st -and $st.done -and $st.buildOk -and $st.nifCount -ge 1 -and $st.triCount -ge 1) "T3b: Build completed with .nif=$($st.nifCount) and .tri=$($st.triCount)"

    $cfgOverlay = Get-Content -LiteralPath "$tmpWs\profiles\bs_fo4_test\mods_generated\_bs_vfs_cfg\Tools\BodySlide\Config.xml" -Raw -Encoding UTF8
    $origCfgAfter = Get-Content -LiteralPath $origCfgPath -Raw -Encoding UTF8
    Assert-BS (($cfgOverlay -match '<Config>') -and ($cfgOverlay -match '<TargetGame>3</TargetGame>') -and ($origCfgAfter -match '<TargetGame>-1</TargetGame>')) "T3c: Virtual Config.xml generated with <TargetGame>3</TargetGame> while original mod Config.xml stays untouched"

    $sessStratum = Get-Content -LiteralPath "$tmpWs\profiles\bs_fo4_test\mods_generated\_bs_session.stratum" -Raw -Encoding UTF8
    Assert-BS (($sessStratum -match 'CBBE_Mod\\Tools\\BodySlide') -and ($sessStratum -match 'Dress_Mod\\Tools\\BodySlide')) "T3d: Temporary _bs_session.stratum merges all active mods' Tools\\BodySlide layers"

    $stratumAfter = Get-Content -LiteralPath "$tmpWs\profiles\bs_fo4_test.stratum" -Raw -Encoding UTF8
    Assert-BS ($stratumAfter -match 'fork_layer=.*BodySlide_Output') "T3e: BodySlide_Output auto-mounted as top fork_layer in .stratum"

    $insAfter = Invoke-RestMethod -Uri "$base/api/bodystudio/inspect?profileId=custom-bs_fo4_test" -Headers $hdrs
    Assert-BS ($insAfter.outputLayerMounted -and $insAfter.outputNifCount -ge 1 -and $insAfter.lastPreset -eq 'CBBE Zeroed Sliders') "T3f: Post-build inspect reflects mounted layer, .nif count & lastPreset"

    # T4: Clear layer & verify full rollback
    $clr = Invoke-RestMethod -Method Post -Uri "$base/api/bodystudio/clear" -Headers $hdrs -ContentType 'application/json' -Body '{"profileId":"custom-bs_fo4_test"}'
    $stratumCleared = Get-Content -LiteralPath "$tmpWs\profiles\bs_fo4_test.stratum" -Raw -Encoding UTF8
    $outStillExists = Test-Path "$tmpWs\profiles\bs_fo4_test\mods_generated\BodySlide_Output"
    Assert-BS ($clr.ok -and -not ($stratumCleared -match 'BodySlide_Output') -and -not $outStillExists) "T4: POST /api/bodystudio/clear cleanly unmounts layer and removes BodySlide_Output"

    # T5: Unsupported engine (Cyberpunk 2077)
    $cpIns = Invoke-RestMethod -Uri "$base/api/bodystudio/inspect?profileId=custom-bs_cp_test" -Headers $hdrs
    Assert-BS ($cpIns.ok -and -not $cpIns.supported -and $cpIns.targetGameCode -eq -1) "T5: Non-Creation engine (cyberpunk2077) returns ok=true, supported=false cleanly"
}
finally {
    if ($uiProc -and -not $uiProc.HasExited) {
        Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 300
    }
    if (Test-Path $tmpWs) { Remove-Item -Recurse -Force $tmpWs -ErrorAction SilentlyContinue }
}

Write-Host "=== RESULT: PASS=$pass FAIL=$fail ===" -ForegroundColor Cyan
if ($fail -gt 0) { exit 1 }
exit 0
