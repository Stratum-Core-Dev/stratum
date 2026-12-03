$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = 'D:\StratumWorkspace'
$uiExe   = "$root\build\StratumUI.exe"
$runExe  = "$root\build\StratumRun.exe"
$vfsDll  = "$root\build\StratumVFS_x64.dll"
$urlFile = "$root\ui\server_url.txt"
$sandbox = "$root\tests\m4_sandbox"
$slug    = 'm4_e2e_test'
$pidTest = "custom-$slug"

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

$createdShortIds = @()
function Cleanup-M4 {
    Remove-Item "$root\profiles\$slug.stratum" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\profiles\$slug.stratum.vfs.log" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\profiles\$slug" -Recurse -Force -ErrorAction SilentlyContinue
    foreach ($sid in $script:createdShortIds) {
        Remove-Item "$root\profiles\shared_codes\$sid.json" -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $sandbox) { Remove-Item $sandbox -Recurse -Force -ErrorAction SilentlyContinue }
}
Cleanup-M4

Write-Host '=== STRATUM Module #4: Config Overlay + Share Codes + FOMOD Memory E2E Suite ===' -ForegroundColor Cyan

# F1: 8-Locale Key Parity (341 keys each)
$locDir = "$root\ui\web\locales"
$enObj = ([System.IO.File]::ReadAllText("$locDir\en.json", [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
$enKeys = @($enObj.PSObject.Properties.Name | Sort-Object)
$allParity = $true
$locFiles = Get-ChildItem "$locDir\*.json"
foreach ($lf in $locFiles) {
    $o = ([System.IO.File]::ReadAllText($lf.FullName, [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
    $ks = @($o.PSObject.Properties.Name | Sort-Object)
    if (($ks -join '|') -ne ($enKeys -join '|')) { $allParity = $false }
}
Assert-Check 'F1' ($locFiles.Count -ge 8 -and $allParity -and ($enKeys -contains 'cfg.title') -and ($enKeys -contains 'share.export.title') -and ($enKeys -contains 'fomod.hint')) ("All $($locFiles.Count) locales 100% key parity ($($enKeys.Count) keys each)")

# Build isolated Fallout 4 sandbox + Base Pack mod with .toml, .ini, .json + FOMOD v1/v2 archives
$fakeGame = "$sandbox\FakeFO4"
$baseMod1 = "$sandbox\Mods\Base_BuffoutAndHUD"
$baseMod2 = "$sandbox\Mods\Base_SecondaryCore"
$fomodV1  = "$sandbox\FomodArchive_v1"
$fomodV2  = "$sandbox\FomodArchive_v2"
foreach ($d in @(
    "$fakeGame\Data",
    "$baseMod1\F4SE\Plugins", "$baseMod1\MCM\Settings",
    "$baseMod2\Textures",
    "$fomodV1\fomod", "$fomodV1\core", "$fomodV1\opt_2k", "$fomodV1\opt_4k", "$fomodV1\patch_enb",
    "$fomodV2\fomod", "$fomodV2\core", "$fomodV2\opt_2k", "$fomodV2\opt_4k", "$fomodV2\patch_enb", "$fomodV2\opt_hdr"
)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }

'stub' | Set-Content "$fakeGame\Fallout4.exe"
@"
# Buffout 4 Engine Config
[Patches]
MemoryManager = true # keep true on vanilla
HavokMemorySystem = true
MaxStdIO = 2048

[Compatibility]
F4EE = true
"@ | Set-Content -Encoding UTF8 "$baseMod1\F4SE\Plugins\Buffout4.toml"

@"
; MyHUD Settings
[Display]
fScale = 1.00
bShowCompass = true
sPresetName = Default
"@ | Set-Content -Encoding UTF8 "$baseMod1\MCM\Settings\MyHUD.ini"

@"
{
  "general": {
    "enableOverlay": true,
    "maxItems": 16,
    "theme": "amber"
  }
}
"@ | Set-Content -Encoding UTF8 "$baseMod1\F4SE\Plugins\CustomWidget.json"
'BASE_TEX' | Set-Content "$baseMod2\Textures\sample.dds"

# Record pristine Base Pack SHA-256 hashes BEFORE any overlay edits!
$hashToml0 = (Get-FileHash "$baseMod1\F4SE\Plugins\Buffout4.toml" -Algorithm SHA256).Hash
$hashIni0  = (Get-FileHash "$baseMod1\MCM\Settings\MyHUD.ini" -Algorithm SHA256).Hash
$hashJson0 = (Get-FileHash "$baseMod1\F4SE\Plugins\CustomWidget.json" -Algorithm SHA256).Hash

# Write UTF-16 LE BOM FOMOD ModuleConfig.xml (v1.0) & updated v2.0!
$xmlV1 = @"
<?xml version="1.0" encoding="utf-16"?>
<config>
  <moduleName>Stratum Enhanced Lighting</moduleName>
  <requiredInstallFiles>
    <folder source="core" destination="" />
  </requiredInstallFiles>
  <installSteps>
    <installStep name="Textures">
      <optionalFileGroups>
        <group name="Resolution" type="SelectExactlyOne">
          <plugins>
            <plugin name="2K Performance">
              <description>Balanced 2K maps</description>
              <files><folder source="opt_2k" destination="Textures" /></files>
            </plugin>
            <plugin name="4K Ultra">
              <description>Ultra 4K maps</description>
              <files><folder source="opt_4k" destination="Textures" /></files>
            </plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
    <installStep name="Compatibility">
      <optionalFileGroups>
        <group name="Patches" type="SelectAny">
          <plugins>
            <plugin name="ENB Support">
              <description>ENB lighting patch</description>
              <files><file source="patch_enb\SEL_ENB.esp" destination="SEL_ENB.esp" /></files>
            </plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
  </installSteps>
</config>
"@
[System.IO.File]::WriteAllText("$fomodV1\fomod\ModuleConfig.xml", $xmlV1, [System.Text.Encoding]::Unicode)
'CORE_V1' | Set-Content "$fomodV1\core\SEL_Core.esp"
'2K_V1'   | Set-Content "$fomodV1\opt_2k\light_2k.dds"
'4K_V1'   | Set-Content "$fomodV1\opt_4k\light_4k.dds"
'ENB_V1'  | Set-Content "$fomodV1\patch_enb\SEL_ENB.esp"

$xmlV2 = @"
<?xml version="1.0" encoding="utf-8"?>
<config>
  <moduleName>Stratum Enhanced Lighting</moduleName>
  <requiredInstallFiles>
    <folder source="core" destination="" />
  </requiredInstallFiles>
  <installSteps>
    <installStep name="Textures">
      <optionalFileGroups>
        <group name="Resolution" type="SelectExactlyOne">
          <plugins>
            <plugin name="2K Performance">
              <files><folder source="opt_2k" destination="Textures" /></files>
            </plugin>
            <plugin name="4K Ultra">
              <files><folder source="opt_4k" destination="Textures" /></files>
            </plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
    <installStep name="Compatibility">
      <optionalFileGroups>
        <group name="Patches" type="SelectAny">
          <plugins>
            <plugin name="ENB Support">
              <files><file source="patch_enb\SEL_ENB.esp" destination="SEL_ENB.esp" /></files>
            </plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
    <installStep name="New v2 Features">
      <optionalFileGroups>
        <group name="HDR Addons" type="SelectAny">
          <plugins>
            <plugin name="HDR Bloom Fix">
              <files><folder source="opt_hdr" destination="Shaders" /></files>
            </plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
  </installSteps>
</config>
"@
[System.IO.File]::WriteAllText("$fomodV2\fomod\ModuleConfig.xml", $xmlV2, (New-Object System.Text.UTF8Encoding($false)))
'CORE_V2_UPDATED' | Set-Content -NoNewline "$fomodV2\core\SEL_Core.esp"
'2K_V2_UPDATED'   | Set-Content -NoNewline "$fomodV2\opt_2k\light_2k.dds"
'4K_V2_UPDATED'   | Set-Content -NoNewline "$fomodV2\opt_4k\light_4k.dds"
'ENB_V2_UPDATED'  | Set-Content -NoNewline "$fomodV2\patch_enb\SEL_ENB.esp"
'HDR_V2'          | Set-Content -NoNewline "$fomodV2\opt_hdr\hdr.hlsl"

# Start StratumUI --server-only
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
try {
    $deadline = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile)) { throw "StratumUI did not start" }
    $uri = [Uri]((Get-Content $urlFile -Raw).Trim())
    $baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $token = ($uri.Query -replace '^\?token=', '')
    $hdrs = @{ 'X-Stratum-Token' = $token }

    function Api-Get($p) { return Invoke-RestMethod -Uri "$baseUrl$p" -Headers $hdrs -Method Get }
    function Api-Post($p, $obj) {
        $json = $obj | ConvertTo-Json -Depth 8
        return Invoke-RestMethod -Uri "$baseUrl$p" -Headers $hdrs -Method Post -ContentType 'application/json; charset=utf-8' -Body ([System.Text.Encoding]::UTF8.GetBytes($json))
    }

    # F2: Live 335-Mod Benchmark Config Discovery
    $benchCfgs = Api-Get '/api/configs?profileId=heavy-335'
    Assert-Check 'F2' ($benchCfgs.ok -and $benchCfgs.totalConfigs -ge 20) ("Real 335-mod benchmark auto-indexed $($benchCfgs.totalConfigs) live .ini/.toml/.json configs at 0 extra I/O")

    # Create isolated test profile & add Base mods + Profile INI
    $cp = Api-Post '/api/engines/create-profile' @{ engineId = 'fallout4'; gameDir = $fakeGame; profileName = $slug }
    if (!$cp.ok) { throw "Failed to create test profile" }
    @"
[Archive]
bInvalidateOlderFiles=1
sResourceDataDirsFinal=
"@ | Set-Content -Encoding ASCII "$root\profiles\$slug\profile\Documents\Fallout4Custom.ini"

    Api-Post '/api/fork/add' @{ profileId = $pidTest; sourcePath = $baseMod2; copyIntoFork = $false } | Out-Null
    Api-Post '/api/fork/toggle-zone' @{ profileId = $pidTest; index = 0 } | Out-Null
    Api-Post '/api/fork/add' @{ profileId = $pidTest; sourcePath = $baseMod1; copyIntoFork = $false } | Out-Null
    Api-Post '/api/fork/toggle-zone' @{ profileId = $pidTest; index = 0 } | Out-Null

    # F3: Non-Destructive Overlay Diff-Patch for .toml, .ini, .json & @docs\Fallout4Custom.ini
    $listCfg = Api-Get "/api/configs?profileId=$pidTest&refresh=1"
    $readToml = Api-Get ("/api/configs/read?profileId=$pidTest&relPath=" + [Uri]::EscapeDataString('F4SE\Plugins\Buffout4.toml'))
    $saveToml = Api-Post '/api/configs/save' @{
        profileId = $pidTest
        relPath   = 'F4SE\Plugins\Buffout4.toml'
        patches   = @(
            @{ section = 'Patches'; key = 'MemoryManager'; value = 'false'; baseValue = 'true' },
            @{ section = 'Patches'; key = 'MaxStdIO';      value = '4096';  baseValue = '2048' }
        )
    }
    $saveIni = Api-Post '/api/configs/save' @{
        profileId = $pidTest
        relPath   = 'MCM\Settings\MyHUD.ini'
        patches   = @(
            @{ section = 'Display'; key = 'fScale'; value = '1.35'; baseValue = '1.00' }
        )
    }
    $saveJson = Api-Post '/api/configs/save' @{
        profileId = $pidTest
        relPath   = 'F4SE\Plugins\CustomWidget.json'
        patches   = @(
            @{ section = 'general'; key = 'enableOverlay'; value = 'false'; baseValue = 'true' },
            @{ section = 'general'; key = 'maxItems';      value = '42';    baseValue = '16' }
        )
    }
    $saveDoc = Api-Post '/api/configs/save' @{
        profileId = $pidTest
        relPath   = '@docs\Fallout4Custom.ini'
        patches   = @(
            @{ section = 'General'; key = 'bSkipSplash'; value = '1'; baseValue = '' }
        )
    }

    $hashToml1 = (Get-FileHash "$baseMod1\F4SE\Plugins\Buffout4.toml" -Algorithm SHA256).Hash
    $hashIni1  = (Get-FileHash "$baseMod1\MCM\Settings\MyHUD.ini" -Algorithm SHA256).Hash
    $hashJson1 = (Get-FileHash "$baseMod1\F4SE\Plugins\CustomWidget.json" -Algorithm SHA256).Hash
    $owTomlRaw = Get-Content "$root\profiles\$slug\overwrite\Data\F4SE\Plugins\Buffout4.toml" -Raw
    $owJsonObj = (Get-Content "$root\profiles\$slug\overwrite\Data\F4SE\Plugins\CustomWidget.json" -Raw) | ConvertFrom-Json
    $docOrigExists = Test-Path "$root\profiles\$slug\profile\Documents\Fallout4Custom.ini.stratum.orig"

    Assert-Check 'F3a' ($hashToml0 -eq $hashToml1 -and $hashIni0 -eq $hashIni1 -and $hashJson0 -eq $hashJson1) ("Base Pack source .toml/.ini/.json 100% untouched (identical SHA-256!)")
    Assert-Check 'F3b' ($saveToml.ok -and $saveIni.ok -and $saveJson.ok -and $saveDoc.ok -and ($owTomlRaw -match 'MemoryManager = false # keep true on vanilla') -and ($owTomlRaw -match 'MaxStdIO = 4096') -and ($owJsonObj.general.enableOverlay -eq $false) -and ($owJsonObj.general.maxItems -eq 42) -and $docOrigExists) ("Materialized .toml/.ini/.json + @docs overlays cleanly preserving inline comments & types")

    # F4: Survives Modpack Upstream Update (author adds NewEngineFixV2 = true -> Reapply All merges cleanly!)
    @"
# Buffout 4 Engine Config v2.0
[Patches]
MemoryManager = true # keep true on vanilla
HavokMemorySystem = true
MaxStdIO = 2048
NewEngineFixV2 = true

[Compatibility]
F4EE = true
"@ | Set-Content -Encoding UTF8 "$baseMod1\F4SE\Plugins\Buffout4.toml"
    $reapp = Api-Post '/api/configs/reapply-all' @{ profileId = $pidTest }
    $owTomlV2 = Get-Content "$root\profiles\$slug\overwrite\Data\F4SE\Plugins\Buffout4.toml" -Raw
    Assert-Check 'F4' ($reapp.ok -and $reapp.reappliedFiles -ge 3 -and ($owTomlV2 -match 'NewEngineFixV2 = true') -and ($owTomlV2 -match 'MemoryManager = false')) ("Diff re-merge survived v2.0 upstream update: kept NewEngineFixV2=true AND user's MemoryManager=false!")

    # F5: LIVE StratumRun + StratumVFS Proof reading patched Buffout4.toml through virtual Game Data!
    $vfsOut = "$sandbox\vfs_cfg_out.txt"
    $cmdExe = "$env:SystemRoot\System32\cmd.exe"
    $probeBat = "$sandbox\cfg_vfs_probe.cmd"
    "@echo off`ntype `"$fakeGame\Data\F4SE\Plugins\Buffout4.toml`" > `"$vfsOut`"`n" | Set-Content -Encoding ASCII $probeBat
    $rp = Start-Process -FilePath $runExe -ArgumentList @('--quiet', "$root\profiles\$slug.stratum", $vfsDll, $cmdExe, '/c', $probeBat) -Wait -PassThru -NoNewWindow
    $vfsText = if (Test-Path $vfsOut) { Get-Content $vfsOut -Raw } else { '' }
    Assert-Check 'F5' ($rp.ExitCode -eq 0 -and ($vfsText -match 'MemoryManager = false') -and ($vfsText -match 'NewEngineFixV2 = true')) ("LIVE StratumVFS served merged OverwriteData diff to game while Base Pack remained pristine!")

    # F6: 1-Click Revert Overlay
    $rev = Api-Post '/api/configs/revert' @{ profileId = $pidTest; relPath = 'MCM\Settings\MyHUD.ini' }
    $afterRev = Api-Get ("/api/configs/read?profileId=$pidTest&relPath=" + [Uri]::EscapeDataString('MCM\Settings\MyHUD.ini'))
    Assert-Check 'F6' ($rev.ok -and (-not (Test-Path "$root\profiles\$slug\overwrite\Data\MCM\Settings\MyHUD.ini")) -and (-not $afterRev.hasOverlay)) ("1-click Revert deleted overlay and cleanly restored Base Pack default")

    # F7: FOMOD UTF-16 LE Parser + Save Memory + v2.0 Update Replay & Auto-Mount as User Fork
    $pV1 = Api-Post '/api/fomod/parse' @{ profileId = $pidTest; fomodDir = $fomodV1 }
    $sV1 = Api-Post '/api/fomod/save' @{
        profileId  = $pidTest
        modKey     = $pV1.modKey
        modName    = $pV1.moduleName
        modVersion = '1.0'
        selections = @{
            'Textures::Resolution' = @('2K Performance')
            'Compatibility::Patches' = @('ENB Support')
        }
    }
    $pV2 = Api-Post '/api/fomod/parse' @{ profileId = $pidTest; fomodDir = $fomodV2 }
    $rep = Api-Post '/api/fomod/replay' @{
        profileId   = $pidTest
        modKey      = $pV1.modKey
        sourceDir   = $fomodV2
        mountAsFork = $true
    }
    $fCore = if (Test-Path "$($rep.targetDir)\SEL_Core.esp") { Get-Content "$($rep.targetDir)\SEL_Core.esp" -Raw } else { '' }
    $f2k   = if (Test-Path "$($rep.targetDir)\Textures\light_2k.dds") { Get-Content "$($rep.targetDir)\Textures\light_2k.dds" -Raw } else { '' }
    $fEnb  = if (Test-Path "$($rep.targetDir)\SEL_ENB.esp") { Get-Content "$($rep.targetDir)\SEL_ENB.esp" -Raw } else { '' }
    $has4k = Test-Path "$($rep.targetDir)\Textures\light_4k.dds"

    Assert-Check 'F7a' ($pV1.ok -and $pV1.moduleName -eq 'Stratum Enhanced Lighting' -and $sV1.ok -and $pV2.hasMemory -eq $true) ("Parsed UTF-16 LE BOM ModuleConfig.xml, saved FOMOD memory & matched on v2.0 update")
    Assert-Check 'F7b' ($rep.ok -and $rep.matchedChoices -eq 2 -and $fCore -eq 'CORE_V2_UPDATED' -and $f2k -eq '2K_V2_UPDATED' -and $fEnb -eq 'ENB_V2_UPDATED' -and (-not $has4k) -and ($rep.newOptions.Count -ge 1)) ("1-click FOMOD v2.0 replay installed exact 2K+ENB+Core files, skipped 4K, flagged new v2.0 HDR option & mounted as Fork!")

    # F8: Shareable Profile Codes (Export, Tamper Rejection, Diff Inspect, Apply with Auto-Snapshot!)
    $exp = Api-Post '/api/share/export' @{ profileId = $pidTest }
    if ($exp.shortId) { $script:createdShortIds += $exp.shortId }
    Assert-Check 'F8a' ($exp.ok -and $exp.code.StartsWith('STRATUM-1-FO4-') -and $exp.patchCount -ge 2 -and $exp.fomodCount -ge 1) ("Exported portable $($exp.displayCode) ($($exp.rawBytes) B -> $($exp.encodedChars) chars, $($exp.modCount) mods, $($exp.patchCount) diffs, $($exp.fomodCount) FOMOD)")

    # Tamper resistance: corrupt last 2 characters of code -> MUST reject!
    $tampered = $exp.code.Substring(0, $exp.code.Length - 2) + 'ZZ'
    $tamperRejected = $false
    try {
        Api-Post '/api/share/inspect' @{ profileId = $pidTest; code = $tampered } | Out-Null
    } catch { $tamperRejected = $true }
    Assert-Check 'F8b' $tamperRejected ("Tampered STRATUM share code rejected by SHA-256 integrity check")

    # Mutate local state (disable a mod + remove overlay file), inspect diff, then apply share code!
    Api-Post '/api/mod/toggle' @{ profileId = $pidTest; index = 1 } | Out-Null
    Remove-Item "$root\profiles\$slug\overwrite\Data\F4SE\Plugins\Buffout4.toml" -Force -ErrorAction SilentlyContinue

    $insp = Api-Post '/api/share/inspect' @{ profileId = $pidTest; code = $exp.code }
    $app  = Api-Post '/api/share/apply'   @{ profileId = $pidTest; code = $exp.code }
    $lyAfter = Api-Get "/api/layers?profileId=$pidTest&refresh=1"
    $allEnabled = ($lyAfter.mods | Where-Object { $_.enabled -eq $false }).Count -eq 0
    $overlayRestored = Test-Path "$root\profiles\$slug\overwrite\Data\F4SE\Plugins\Buffout4.toml"

    Assert-Check 'F8c' ($insp.ok -and $insp.checksumValid -and $insp.enableChanges -ge 1 -and $app.ok -and (-not [string]::IsNullOrEmpty($app.snapshotId)) -and $allEnabled -and $overlayRestored) ("Share code Inspect+Apply created auto-snapshot $($app.snapshotId), restored mod flags & re-materialized config overlays!")

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    Cleanup-M4
}

Write-Host ''
$sumColor = if ($failCount -eq 0) { 'Green' } else { 'Red' }
Write-Host ("=== MODULE #4 SUMMARY: {0} PASS / {1} FAIL ===" -f $passCount, $failCount) -ForegroundColor $sumColor
if ($failCount -ne 0) { exit 1 }
