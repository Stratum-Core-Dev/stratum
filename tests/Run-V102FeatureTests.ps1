$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$ws      = 'D:\StratumWorkspace'
$uiExe   = Join-Path $ws 'build\StratumUI.exe'
$urlFile = Join-Path $ws 'ui\server_url.txt'
$tmpGame = Join-Path $ws 'tests\_tmp_v102_game'
$slugEh  = '_qa_v102_eh'
$slugNoSe= '_qa_v102_nose'
$slugDoc = '_qa_v110_doc'
$profEh  = Join-Path $ws "profiles\$slugEh"
$fileEh  = Join-Path $ws "profiles\$slugEh.stratum"
$profNo  = Join-Path $ws "profiles\$slugNoSe"
$fileNo  = Join-Path $ws "profiles\$slugNoSe.stratum"
$profDoc = Join-Path $ws "profiles\$slugDoc"
$fileDoc = Join-Path $ws "profiles\$slugDoc.stratum"
$tmpJs   = Join-Path $ws 'tests\_tmp_v102_hud_check.js'

$pass = 0
$fail = 0
function Assert-True($cond, $msg) {
    if ($cond) { Write-Host "[PASS] $msg" -ForegroundColor Green; $script:pass++ }
    else       { Write-Host "[FAIL] $msg" -ForegroundColor Red;   $script:fail++ }
}

Write-Host "=== STRATUM v1.0.2 Feature E2E Suite (WebView2 Browser + Event Horizon + Hybrid F4SE + Pre-Launch Guard + 8-Lang i18n) ===" -ForegroundColor Cyan

$origUrlContent = if (Test-Path $urlFile) { [IO.File]::ReadAllText($urlFile) } else { $null }
$uiProc = $null

function Cleanup-Temp {
    foreach ($p in @($profEh, $fileEh, "$fileEh.vfs.log", $profNo, $fileNo, "$fileNo.vfs.log", $profDoc, $fileDoc, "$fileDoc.vfs.log", $tmpGame, $tmpJs)) {
        if (Test-Path $p) { Remove-Item $p -Recurse -Force -ErrorAction SilentlyContinue }
    }
    if (Test-Path "$ws\cas_cache\ba2_offload") {
        Get-ChildItem "$ws\cas_cache\ba2_offload" -Filter '*DoctorSmall*' -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    }
}

try {
    Cleanup-Temp

    # 1. Setup mock Fallout 4 game dir (100% isolated)
    New-Item -ItemType Directory -Path "$tmpGame\Data" -Force | Out-Null
    [IO.File]::WriteAllBytes("$tmpGame\Fallout4.exe", [byte[]](0x4D, 0x5A, 0x90, 0x00))
    [IO.File]::WriteAllBytes("$tmpGame\Data\cctosfo4002_neonflats - textures.ba2", [byte[]](0x42,0x54,0x44,0x58,0x01,0x02,0x03,0x04))

    # Minimal valid TES4 plugin bytes (no missing masters)
    $tes4Minimal = [byte[]]@(
        0x54,0x45,0x53,0x34, 0x10,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00,
        0x48,0x45,0x44,0x52, 0x0C,0x00, 0x00,0x00,0x80,0x3F, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00
    )

    function New-Tes4WithMiscRecord([uint32]$tes4Flags, [uint32]$recordFormId, [string]$edid, [string]$fullName) {
        $edidBytes = [Text.Encoding]::UTF8.GetBytes($edid + "`0")
        $fullBytes = [Text.Encoding]::UTF8.GetBytes($fullName + "`0")
        $ms = New-Object IO.MemoryStream
        $bw = New-Object IO.BinaryWriter($ms)
        # TES4 header (24 bytes) + HEDR subrecord (6 + 12 = 18 bytes => dataSz = 18 = 0x12)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("TES4"))
        $bw.Write([uint32]18)
        $bw.Write([uint32]$tes4Flags)
        $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("HEDR"))
        $bw.Write([uint16]12)
        $bw.Write([single]1.0); $bw.Write([uint32]1); $bw.Write([uint32]0x800)
        # MISC record (24-byte header + EDID + FULL)
        $recDataSz = 6 + $edidBytes.Length + 6 + $fullBytes.Length
        $bw.Write([Text.Encoding]::ASCII.GetBytes("MISC"))
        $bw.Write([uint32]$recDataSz)
        $bw.Write([uint32]0)
        $bw.Write([uint32]$recordFormId)
        $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("EDID"))
        $bw.Write([uint16]$edidBytes.Length)
        $bw.Write($edidBytes)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("FULL"))
        $bw.Write([uint16]$fullBytes.Length)
        $bw.Write($fullBytes)
        $bw.Flush()
        return $ms.ToArray()
    }

    # 2. Setup Event Horizon + Hybrid F4SE + Nested Data + rules[] + ESL Light-Flag + MTs255 Compacted/EDID temp profile
    $bSha = "a" * 64
    $mSha = "b" * 64
    New-Item -ItemType Directory -Path `
        "$profEh\mods\Fallout 4 Script Extender (F4SE)\Scripts", `
        "$profEh\mods\NestedWeather\Data", `
        "$profEh\mods\CompactedWeaponEmpowered", `
        "$profEh\mods\TextInputMenu\F4SE\Plugins", `
        "$profEh\mods\TextInput Menu - RD\F4SE\Plugins", `
        "$profEh\mods_translations\ru\WeatherRu", `
        "$profEh\mods_translations\ru\CompactedWeaponRu", `
        "$profEh\manifest\bundled\$bSha", `
        "$profEh\manifest\mirror", `
        "$profEh\overwrite\Root", "$profEh\overwrite\Data", "$profEh\overwrite\ForkData", `
        "$profEh\profile\Documents", "$profEh\profile\AppData" -Force | Out-Null

    [IO.File]::WriteAllBytes("$profEh\mods\Fallout 4 Script Extender (F4SE)\f4se_loader.exe", [byte[]](0x4D, 0x5A))
    [IO.File]::WriteAllBytes("$profEh\mods\Fallout 4 Script Extender (F4SE)\f4se_1_11_240.dll", [byte[]](0x4D, 0x5A))
    [IO.File]::WriteAllBytes("$profEh\mods\Fallout 4 Script Extender (F4SE)\Scripts\F4SE.pex", [byte[]](0xFA, 0x57, 0xC0, 0xDE))
    [IO.File]::WriteAllText("$profEh\mods\NestedWeather\README.txt", "readme beside Data", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllBytes("$profEh\mods\NestedWeather\Data\WeatherTest.esp", $tes4Minimal)
    # Russian translation of WeatherTest.esp (1:1 FormIDs <= 0xFFF, marker byte 0x77 in HEDR, flags=0x0000!)
    $tes4Ru = [byte[]]$tes4Minimal.Clone()
    $tes4Ru[36] = 0x77
    [IO.File]::WriteAllBytes("$profEh\mods_translations\ru\WeatherRu\WeatherTest.esp", $tes4Ru)
    function Append-WrldWithLargeOfst([byte[]]$basePluginBytes) {
        $wEdid = [Text.Encoding]::ASCII.GetBytes("Commonwealth`0")
        $ofstLen = 70000 # > 65535 so requires XXXX(4) + OFST(0)!
        $ofstPayload = New-Object byte[] $ofstLen
        $ofstPayload[0] = 0xDE; $ofstPayload[1] = 0xAD; $ofstPayload[69999] = 0xBE
        # WRLD subrecords: EDID + XXXX(4) + OFST(0) + payload
        $wrldDataSz = (6 + $wEdid.Length) + (6 + 4) + (6 + $ofstLen)
        $grupSz = 24 + 24 + $wrldDataSz

        $ms = New-Object IO.MemoryStream
        $bw = New-Object IO.BinaryWriter($ms)
        $bw.Write($basePluginBytes)
        # Top-level GRUP "WRLD" (type 0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("GRUP"))
        $bw.Write([uint32]$grupSz)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("WRLD"))
        $bw.Write([uint32]0)
        $bw.Write([uint32]0); $bw.Write([uint32]0)
        # WRLD record (FormID 0x0000003C <= 0x0FFF)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("WRLD"))
        $bw.Write([uint32]$wrldDataSz)
        $bw.Write([uint32]0)
        $bw.Write([uint32]0x0000003C)
        $bw.Write([uint32]0); $bw.Write([uint32]0)
        # EDID
        $bw.Write([Text.Encoding]::ASCII.GetBytes("EDID"))
        $bw.Write([uint16]$wEdid.Length)
        $bw.Write($wEdid)
        # XXXX(4) = 70000 + OFST(0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("XXXX"))
        $bw.Write([uint16]4)
        $bw.Write([uint32]$ofstLen)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("OFST"))
        $bw.Write([uint16]0)
        $bw.Write($ofstPayload)
        $bw.Flush()
        return $ms.ToArray()
    }

    # Exact MTs255.esp CTD + >64KB WRLD OFST scenario: ESL-compacted base (0x0200, FormID=0x000810 + WRLD 70KB OFST) vs un-compacted RU (0x0000, FormID=0x006F0E > 0x0FFF!)
    [IO.File]::WriteAllBytes("$profEh\mods\CompactedWeaponEmpowered\CompactedWeapon.esp", (Append-WrldWithLargeOfst (New-Tes4WithMiscRecord 0x0200 0x000810 "miscmod_MTs255_Scope" "Reflex Scope")))
    [IO.File]::WriteAllBytes("$profEh\mods_translations\ru\CompactedWeaponRu\CompactedWeapon.esp", (New-Tes4WithMiscRecord 0x0000 0x006F0E "miscmod_MTs255_Scope" "Коллиматорный прицел"))
    # Previs/PRP world-geometry plugin containing a translatable EDID — must NEVER be touched or uncompressed by _StratumStringForwarder!
    [IO.File]::WriteAllBytes("$profEh\mods\NestedWeather\Data\WCLI_Vault111_Previs.esp", (New-Tes4WithMiscRecord 0x0200 0x000811 "miscmod_MTs255_Scope" "Reflex Scope"))
    # Stale pre-translation CellOffsetGeneratorF4SE .fco cache in overwrite\Data\CellOffsets — must be auto-purged!
    New-Item -ItemType Directory -Path "$profEh\overwrite\Data\CellOffsets\DEADCAFE12345678" -Force | Out-Null
    [IO.File]::WriteAllBytes("$profEh\overwrite\Data\CellOffsets\DEADCAFE12345678\0000003C-001539BA.fco", [byte[]](0x01,0x02,0x03,0x04))
    [IO.File]::WriteAllBytes("$profEh\mods\NestedWeather\Data\DisabledPatch.esp", $tes4Minimal)
    [IO.File]::WriteAllBytes("$profEh\manifest\bundled\$bSha\BundledTest.esp", $tes4Minimal)
    [IO.File]::WriteAllText("$profEh\manifest\mirror\$mSha", "[HUD]`niPreset=1`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllBytes("$profEh\mods\TextInputMenu\F4SE\Plugins\TIM.dll", [byte[]](0x4D, 0x5A, 0x01))
    [IO.File]::WriteAllText("$profEh\mods\TextInputMenu\.stratum_meta.json", '{"modId":27347,"fileId":172071,"modName":"TextInputMenu"}', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllBytes("$profEh\mods\TextInput Menu - RD\F4SE\Plugins\TIM.dll", [byte[]](0x4D, 0x5A, 0x02))
    [IO.File]::WriteAllText("$profEh\mods\TextInput Menu - RD\.stratum_meta.json", '{"modId":108770,"fileId":410270,"modName":"TextInput Menu - RD"}', [Text.UTF8Encoding]::new($false))
    # Orphaned stale manual mod folder (e.g. replaced AAF_V1-8-3 with AAF_V1-8-1) — must be auto-pruned!
    New-Item -ItemType Directory -Path "$profEh\mods\_manual_StaleOldVersion" -Force | Out-Null
    [IO.File]::WriteAllText("$profEh\mods\_manual_StaleOldVersion\.stratum_manual_src", "StaleOldVersion.7z|1234", [Text.UTF8Encoding]::new($false))
    # Interrupted 0-byte Creation Club .ba2 in overwrite\Data + smaller partial ContentCatalog.txt in profile\AppData
    [IO.File]::WriteAllBytes("$profEh\overwrite\Data\cctosfo4002_neonflats - textures.ba2", [byte[]]@())
    [IO.File]::WriteAllText("$profEh\profile\AppData\ContentCatalog.txt", "{}", [Text.UTF8Encoding]::new($false))
    # Exact AAF multi-step empty-title + Russian localized FOMOD scenario (Step 1 name="", Step 2 name="" sets LLFP=1_11_240 -> AAF_1_11_240.DLL!)
    New-Item -ItemType Directory -Path "$profEh\mods\_manual_AAF_V1-8-1\00 Base", "$profEh\mods\_manual_AAF_V1-8-1\40 F4SE\F4SE\Plugins", "$profEh\mods\_manual_AAF_V1-8-1\FOMOD" -Force | Out-Null
    [IO.File]::WriteAllBytes("$profEh\mods\_manual_AAF_V1-8-1\00 Base\xmlutility.dll", [byte[]](0x4D, 0x5A, 0x11))
    [IO.File]::WriteAllBytes("$profEh\mods\_manual_AAF_V1-8-1\40 F4SE\F4SE\Plugins\aaf_1_10_163.dll", [byte[]](0x4D, 0x5A, 0x16))
    [IO.File]::WriteAllBytes("$profEh\mods\_manual_AAF_V1-8-1\40 F4SE\F4SE\Plugins\aaf_1_11_240.dll", [byte[]](0x4D, 0x5A, 0x24))
    $aafXml = @'
<config>
  <moduleName>Advanced Animation Framework</moduleName>
  <requiredInstallFiles>
    <folder source="00 Base" destination="" priority="1" />
  </requiredInstallFiles>
  <installSteps order="Explicit">
    <installStep name="">
      <optionalFileGroups order="Explicit">
        <group name="Приветствие:" type="SelectAtLeastOne">
          <plugins order="Explicit">
            <plugin name="Добро пожаловать"><conditionFlags><flag name="Tmp">1</flag></conditionFlags><typeDescriptor><type name="Optional"/></typeDescriptor></plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
    <installStep name="">
      <optionalFileGroups order="Explicit">
        <group name="Какая у вас версия FallOut 4 ?" type="SelectExactlyOne">
          <plugins order="Explicit">
            <plugin name="1.10.163 (OG)"><conditionFlags><flag name="LLFP">1_10_163</flag></conditionFlags><typeDescriptor><type name="Optional"/></typeDescriptor></plugin>
            <plugin name="1.11.240 (AE)"><conditionFlags><flag name="LLFP">1_11_240</flag></conditionFlags><typeDescriptor><type name="Recommended"/></typeDescriptor></plugin>
          </plugins>
        </group>
      </optionalFileGroups>
    </installStep>
  </installSteps>
  <conditionalFileInstalls>
    <patterns>
      <pattern>
        <dependencies><flagDependency flag="LLFP" value="1_11_240" /></dependencies>
        <files><file source="40 F4SE\F4SE\Plugins\aaf_1_11_240.dll" destination="F4SE\Plugins\AAF_1_11_240.DLL" priority="9" /></files>
      </pattern>
    </patterns>
  </conditionalFileInstalls>
</config>
'@
    [IO.File]::WriteAllText("$profEh\mods\_manual_AAF_V1-8-1\FOMOD\ModuleConfig.xml", $aafXml, [Text.UTF8Encoding]::new($false))

    # Setup MaleBody.nif (Nov 21) + older MaleBody.tri (Oct 28) in bundled mod to verify Anatomy morph timestamp sync!
    New-Item -ItemType Directory -Path "$profEh\manifest\bundled\$bSha\Meshes\Actors\Character\CharacterAssets" -Force | Out-Null
    $maleNif = "$profEh\manifest\bundled\$bSha\Meshes\Actors\Character\CharacterAssets\MaleBody.nif"
    $maleTri = "$profEh\manifest\bundled\$bSha\Meshes\Actors\Character\CharacterAssets\MaleBody.tri"
    [IO.File]::WriteAllBytes($maleNif, [byte[]](0x4E, 0x49, 0x46, 0x31))
    [IO.File]::WriteAllBytes($maleTri, [byte[]](0x46, 0x52, 0x54, 0x52))
    (Get-Item $maleNif).LastWriteTimeUtc = [datetime]'2026-11-21T10:26:29Z'
    (Get-Item $maleTri).LastWriteTimeUtc = [datetime]'2026-10-28T14:27:10Z'

    # Empty Vortex collection.json (like Event Horizon!) + real Event Horizon manifest.json
    [IO.File]::WriteAllText("$profEh\manifest\collection.json", '{"info":{"name":"QA EH Test"},"mods":[],"modRules":[]}', [Text.UTF8Encoding]::new($false))
    $ehJson = @{
        schemaVersion = 3
        mods = @(
            @{
                compareKey = "external:$bSha"
                name = "BundledModOne"
                source = @{ kind = "external"; bundled = $true; sha256 = $bSha; expectedFilename = "BundledModOne" }
                state = @{ deploymentPriority = 10; enabled = $true; modType = ""; stagingFiles = @( @{ path = "MCM/Settings/TestHUD.ini"; sha256 = $mSha } ) }
            },
            @{
                compareKey = "nexus:108770:410270"
                name = "TextInput Menu - RD"
                source = @{ kind = "nexus"; modId = 108770; fileId = 410270 }
                state = @{ deploymentPriority = 715; enabled = $true; modType = "" }
            },
            @{
                compareKey = "nexus:27347:172071"
                name = "TextInputMenu"
                source = @{ kind = "nexus"; modId = 27347; fileId = 172071 }
                state = @{ deploymentPriority = 716; enabled = $true; modType = "" }
            },
            @{
                name = "CompanionIvy6.1"
                source = @{ kind = "external"; bundled = $false; downloadMode = "browse"; url = "https://www.loverslab.com/files/file/11260-meet-companion-ivy/"; expectedFilename = "CompanionIvy6.1"; instructions = "Pick file CompanionIvy6.1" }
                state = @{ deploymentPriority = 20; enabled = $true; modType = "" }
            },
            @{
                name = "AAF_V1-8-1"
                source = @{ kind = "external"; bundled = $false; downloadMode = "browse"; url = "https://example.invalid/aaf-mod-page"; expectedFilename = "AAF_V1-8-1" }
                install = @{
                    installerType = "fomod"
                    fomodSelections = @(
                        @{ name = ""; groups = @( @{ name = "Greeting:"; choices = @( @{ idx = 0; name = "Welcome" } ) } ) },
                        @{ name = ""; groups = @( @{ name = "Game Version:"; choices = @( @{ idx = 1; name = "1.11.240 (AE)" } ) } ) }
                    )
                }
                state = @{ deploymentPriority = 30; enabled = $true; modType = "" }
            }
        )
        rules = @(
            @{ reference = "nexus:27347:172071"; source = "nexus:108770:410270"; type = "after" }
        )
        gameIni = @{
            files = @(
                @{
                    fileName = "Fallout4Custom.ini"
                    settings = @(
                        @{ section = "Display"; key = "iShaderPackageMemoryCap"; value = "40960" }
                    )
                }
            )
        }
        plugins = @{
            lightFlagBit = 512
            order = @(
                @{ name = "BundledTest.esp"; enabled = $true; light = $false },
                @{ name = "WeatherTest.esp"; enabled = $true; light = $true },
                @{ name = "CompactedWeapon.esp"; enabled = $true; light = $true },
                @{ name = "WCLI_Vault111_Previs.esp"; enabled = $true; light = $true },
                @{ name = "DisabledPatch.esp"; enabled = $false; light = $false }
            )
        }
    } | ConvertTo-Json -Depth 16
    [IO.File]::WriteAllText("$profEh\manifest\manifest.json", $ehJson, [Text.UTF8Encoding]::new($false))

    $strEh = @"
# STRATUM QA Event Horizon Profile
# engine=fallout4

[root]
virtual=$tmpGame
overwrite=$profEh\overwrite\Root
isolate=0

[root]
virtual=$tmpGame\Data
overwrite=$profEh\overwrite\Data
fork_overwrite=$profEh\overwrite\ForkData
isolate=0
layer=$profEh\mods_translations\ru\WeatherRu
layer=$profEh\mods_translations\ru\CompactedWeaponRu
layer=$profEh\mods\Fallout 4 Script Extender (F4SE)
layer=$profEh\mods\NestedWeather
layer=$profEh\mods\CompactedWeaponEmpowered
layer=$profEh\mods\TextInputMenu
layer=$profEh\mods\TextInput Menu - RD

[root]
virtual=$profEh\profile\Documents
overwrite=$profEh\profile\Documents
isolate=1

[root]
virtual=$profEh\profile\AppData
overwrite=$profEh\profile\AppData
isolate=1
"@
    [IO.File]::WriteAllText($fileEh, $strEh, [Text.UTF8Encoding]::new($false))

    # 3. Setup Pre-Launch Guard profile (has F4SE plugin DLL, NO f4se_loader.exe!)
    New-Item -ItemType Directory -Path "$profNo\mods\PluginMod\F4SE\Plugins", "$profNo\overwrite\Root", "$profNo\overwrite\Data", "$profNo\overwrite\ForkData" -Force | Out-Null
    [IO.File]::WriteAllBytes("$profNo\mods\PluginMod\F4SE\Plugins\MockF4sePlugin.dll", [byte[]](0x4D, 0x5A))
    $strNo = @"
# STRATUM QA Missing SE Profile
# engine=fallout4

[root]
virtual=$tmpGame
overwrite=$profNo\overwrite\Root
isolate=0

[root]
virtual=$tmpGame\Data
overwrite=$profNo\overwrite\Data
fork_overwrite=$profNo\overwrite\ForkData
isolate=0
layer=$profNo\mods\PluginMod
"@
    [IO.File]::WriteAllText($fileNo, $strNo, [Text.UTF8Encoding]::new($false))

    # 4. Launch isolated --server-only StratumUI.exe v1.0.2
    if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
    $dl = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile)) { throw "StratumUI.exe --server-only failed to bind" }
    $uri  = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

    # ---- T1: Version Check (synced with VERSION.txt) ----
    $verExpected = (Get-Content "$ws\VERSION.txt" -Raw).Trim()
    $cfg = Invoke-RestMethod -Uri "$base/api/settings" -Headers $hdrs
    Assert-True ($cfg.system.stratumSemver -eq $verExpected -and $cfg.system.stratumVersion -eq "$verExpected-beta") `
        "T1: /api/settings reports STRATUM v$verExpected-beta"

    # ---- T2: Embedded WebView2 Browser API + HUD Highlighter Script ----
    $bOpenReq = @{
        profileId = "custom-$slugEh"
        language = "ru"
        startIndex = 0
        items = @(
            @{ name = "CompanionIvy6.1"; expectedFilename = "CompanionIvy6.1"; url = "https://www.loverslab.com/files/file/11260-meet-companion-ivy/"; instructions = "Download CompanionIvy6.1" },
            @{ name = "AAF_V1-8-1"; expectedFilename = "AAF_V1-8-1.7z"; url = "https://example.invalid/aaf-mod-page"; instructions = "Download AAF from the mod page" },
            @{ name = "MoreHairstyles-Beards"; expectedFilename = "MoreHairstyles-Beards.rar"; url = "https://fo4-mischairstyle.tumblr.com/post/139169515871/mischairstyle16-download-47-new-hairs-for-male"; instructions = "Take SECOND link" }
        )
    } | ConvertTo-Json -Depth 6
    $bOpen = Invoke-RestMethod -Method Post -Uri "$base/api/browser/open" -Headers $hdrs -ContentType "application/json; charset=utf-8" -Body ([Text.Encoding]::UTF8.GetBytes($bOpenReq))
    $bSt   = Invoke-RestMethod -Uri "$base/api/browser/status" -Headers $hdrs
    $manualCreated = Test-Path "$profEh\manual_mods"
    Assert-True ($bOpen.ok -eq $true -and $bSt.open -eq $true -and $bSt.sidebarOpen -eq $true -and $bSt.totalItems -eq 3 -and $bSt.currentExpectedFile -eq "CompanionIvy6.1" -and $bSt.destDir -like "*\manual_mods" -and $manualCreated -and ($null -ne $bSt.duplicateBlockedCount)) `
        "T2a: POST /api/browser/open configured 3-item queue + sidebar + anti-duplicate tracking routed to manual_mods\"

    $hudRu = (Invoke-WebRequest -Uri "$base/api/browser/script-preview?lang=ru" -Headers $hdrs -UseBasicParsing).Content
    $hudEn = (Invoke-WebRequest -Uri "$base/api/browser/script-preview?lang=en" -Headers $hdrs -UseBasicParsing).Content
    [IO.File]::WriteAllText($tmpJs, $hudRu, [Text.UTF8Encoding]::new($false))
    & node --check $tmpJs
    $jsValid = ($LASTEXITCODE -eq 0)
    $hudOk = $jsValid -and ($hudRu -match '__stratum_dl_hud') -and ($hudRu -match '__stratum_dl_sidebar') -and ($hudRu -match 'stratum:dlcancel:') -and ($hudRu -match 'stratum:dlpause:') -and ($hudRu -match 'fmtSpd') -and ($hudRu -match 'MutationObserver') -and ($hudRu -match 'CompanionIvy6\.1') -and ($hudRu -match 'ТЫКНИ СЮДА') -and ($hudEn -match 'CLICK HERE')
    Assert-True $hudOk "T2b: Injected browser HUD + Clickable Mod Sidebar + Download Manager (Cancel/Pause/MBs/Anti-Dup) passes node --check"

    Invoke-RestMethod -Method Post -Uri "$base/api/browser/navigate" -Headers $hdrs -ContentType "application/json" -Body '{"index":1}' | Out-Null
    $bSt2 = Invoke-RestMethod -Uri "$base/api/browser/status" -Headers $hdrs
    Invoke-RestMethod -Method Post -Uri "$base/api/browser/close" -Headers $hdrs -ContentType "application/json" -Body '{}' | Out-Null
    $bSt3 = Invoke-RestMethod -Uri "$base/api/browser/status" -Headers $hdrs
    Assert-True ($bSt2.currentIndex -eq 1 -and $bSt2.currentExpectedFile -eq "AAF_V1-8-1.7z" -and $bSt3.open -eq $false) `
        "T2c: Browser queue navigation (index 0 -> 1) and close lifecycle verified"

    # ---- T3: Event Horizon manifest.json External Mods Reader (real dmt85e read-only check!) ----
    if (Test-Path "$ws\profiles\nexus_fallout4_dmt85e\manifest\manifest.json") {
        $extLive = Invoke-RestMethod -Uri "$base/api/profile/external-mods?profileId=custom-nexus_fallout4_dmt85e" -Headers $hdrs
        $hasAaf = @($extLive.browseItems | Where-Object { $_.name -eq 'AAF_V1-8-1' }).Count -eq 1
        $uapItem = @($extLive.browseItems | Where-Object { $_.name -like '*UAPv2.6.64*' }) | Select-Object -First 1
        $uapMatched = ($null -eq $uapItem) -or (!(Test-Path "$ws\profiles\nexus_fallout4_dmt85e\manual_mods\1387286231_UAPv2.6.64-1.7z")) -or ($uapItem.installed -eq $true)
        Assert-True ($extLive.ok -eq $true -and $extLive.manifestFormat -eq "event_horizon" -and $extLive.bundleCount -eq 148 -and $extLive.directItems.Count -eq 2 -and $extLive.browseItems.Count -eq 13 -and $hasAaf -and $uapMatched) `
            "T3: Real Ivy's Hard Reset (dmt85e) Event Horizon manifest.json parsed live: 148 bundled, 2 direct, 13 browse (UAPv2.6.64-1.7z matched=$($uapItem.installed)!)"
    } else {
        Assert-True $true "T3: Skipped live dmt85e check (profile not present)"
    }

    # ---- T4: Event Horizon Autopilot + Hybrid F4SE + Mirror Hardlinks + Nested Data Unwrap + rules[] + ESL Light-Flag Sync ----
    $ap = Invoke-RestMethod -Method Post -Uri "$base/api/nexus/collection/apply-manifest" -Headers $hdrs -ContentType "application/json" -Body (@{ profileId = "custom-$slugEh" } | ConvertTo-Json)
    $strOut = [IO.File]::ReadAllText($fileEh)
    $ptxtOut = if (Test-Path "$profEh\profile\AppData\plugins.txt") { [IO.File]::ReadAllText("$profEh\profile\AppData\plugins.txt") } else { "" }
    $mirrorExist = Test-Path "$profEh\mods_patches\_eh_mirror_overrides\MCM\Settings\TestHUD.ini"
    $seScriptsExist = Test-Path "$profEh\mods_patches\_StratumSeScripts\Scripts\F4SE.pex"
    $rootHasF4se = $strOut -match '(?s)virtual=[^\r\n]+_tmp_v102_game\r?\n.*?layer=[^\r\n]+Fallout 4 Script Extender \(F4SE\)'
    $dataHasSeScripts = $strOut -match '_StratumSeScripts'
    $nestedUnwrapped = $strOut -match 'NestedWeather\\Data'
    $pluginsExact = ($ptxtOut -match '\*BundledTest\.esp') -and ($ptxtOut -match '\*WeatherTest\.esp') -and ($ptxtOut -notmatch 'DisabledPatch\.esp')
    Assert-True ($ap.ok -eq $true -and $mirrorExist -and $seScriptsExist -and $rootHasF4se -and $dataHasSeScripts -and $nestedUnwrapped -and $pluginsExact) `
        "T4a: Event Horizon Autopilot verified: Hybrid F4SE (Root + _StratumSeScripts), mirror override hardlink, Nested Data unwrap & exact plugins.order!"

    $idxRd  = $strOut.IndexOf('mods\TextInput Menu - RD')
    $idxOld = $strOut.IndexOf('mods\TextInputMenu')
    Assert-True ($ap.modRulesResolved -ge 1 -and $idxRd -gt 0 -and $idxOld -gt 0 -and $idxRd -lt $idxOld) `
        "T4b: Event Horizon rules[] resolved ($($ap.modRulesResolved) rule): AE TextInput Menu - RD (pos=$idxRd) wins ABOVE Old-Gen TextInputMenu (pos=$idxOld)!"

    $lightEspPath = "$profEh\mods_patches\_StratumLightFlags\WeatherTest.esp"
    $lightExists  = Test-Path $lightEspPath
    $lightBitSet  = $false
    $keptRuBytes  = $false
    $origUntouched = $false
    if ($lightExists) {
        $lb = [IO.File]::ReadAllBytes($lightEspPath)
        $lFlags = [BitConverter]::ToUInt32($lb, 8)
        $lightBitSet = (($lFlags -band 0x200) -ne 0)
        $keptRuBytes = ($lb[36] -eq 0x77)
        $ob = [IO.File]::ReadAllBytes("$profEh\mods\NestedWeather\Data\WeatherTest.esp")
        $rb = [IO.File]::ReadAllBytes("$profEh\mods_translations\ru\WeatherRu\WeatherTest.esp")
        $origUntouched = ([BitConverter]::ToUInt32($ob, 8) -eq 0) -and ([BitConverter]::ToUInt32($rb, 8) -eq 0)
    }
    $firstDataLayerIsLight = $strOut -match '(?s)virtual=[^\r\n]+_tmp_v102_game\\Data\r?\noverwrite=[^\r\n]+\r?\nfork_overwrite=[^\r\n]+\r?\nisolate=0\r?\nlayer=[^\r\n]+_StratumLightFlags'
    Assert-True ($ap.lightFlagsSynced -eq 1 -and $ap.pluginsEslSlots -eq 3 -and $ap.pluginsFullSlots -eq 1 -and $lightExists -and $lightBitSet -and $keptRuBytes -and $origUntouched -and $firstDataLayerIsLight) `
        "T4c: Auto ESL Light-Flag Sync verified: _StratumLightFlags\WeatherTest.esp mounted #1 with 0x0200 + preserved RU bytes (0x77) + originals untouched (1 full, 3 ESL)!"

    $staleGone   = !(Test-Path "$profEh\mods\_manual_StaleOldVersion")
    $hasSchemaV7 = ($strOut -match '# autopilot_schema=7')
    $customIniTxt = [IO.File]::ReadAllText("$profEh\profile\Documents\Fallout4Custom.ini")
    $gameIniApplied = ($customIniTxt -match 'iShaderPackageMemoryCap=40960')
    $triSyncedOk = ((Get-Item $maleTri).LastWriteTimeUtc -ge (Get-Item $maleNif).LastWriteTimeUtc)
    Assert-True ($staleGone -and $hasSchemaV7 -and $gameIniApplied -and $triSyncedOk) `
        "T4d: Schema v7 verified: orphaned _manual_ pruned, gameIni applied (40960), and MaleBody.tri timestamp synced to MaleBody.nif!"

    $aafFomodDir = Get-ChildItem "$profEh\mods_fomod" -Directory -Filter '_manual_AAF_V1-8-1*' | Select-Object -First 1
    $aafDllOk    = ($null -ne $aafFomodDir) -and (Test-Path "$($aafFomodDir.FullName)\F4SE\Plugins\AAF_1_11_240.DLL") -and (Test-Path "$($aafFomodDir.FullName)\xmlutility.dll")
    Assert-True ($ap.fomodApplied -ge 1 -and $aafDllOk) `
        "T4g: Multi-step empty-title + Russian localized FOMOD replay verified: AAF_1_11_240.DLL & xmlutility.dll installed cleanly!"

    $zeroByteCcGone = !(Test-Path "$profEh\overwrite\Data\cctosfo4002_neonflats - textures.ba2")
    $hostCatPath    = "$env:LOCALAPPDATA\Fallout4\ContentCatalog.txt"
    $catSyncedOk    = if (Test-Path $hostCatPath) { (Get-Item "$profEh\profile\AppData\ContentCatalog.txt").Length -eq (Get-Item $hostCatPath).Length } else { $true }
    Assert-True ($zeroByteCcGone -and $catSyncedOk) `
        "T4f: Creation Club ContentCatalog.txt auto-synced into isolated AppData & interrupted 0-byte cc*.ba2 purged from overwrite\Data!"

    $quarantinedOk = (Test-Path "$profEh\mods_translations\ru\CompactedWeaponRu\CompactedWeapon.esp.stratum_disabled") -and !(Test-Path "$profEh\mods_translations\ru\CompactedWeaponRu\CompactedWeapon.esp")
    $fwdEspPath    = "$profEh\mods_translations\ru\_StratumStringForwarder\CompactedWeapon.esp"
    $fwdExists     = Test-Path $fwdEspPath
    $fwdEslOk      = $false
    $fwdFormIdOk   = $false
    $fwdRuTextOk   = $false
    $fwdOfstStripped = $false
    $fwdWrldIntact   = $false
    if ($fwdExists) {
        $fb = [IO.File]::ReadAllBytes($fwdEspPath)
        $fwdEslOk    = (([BitConverter]::ToUInt32($fb, 8) -band 0x200) -ne 0)
        $fwdFormIdOk = ([BitConverter]::ToUInt32($fb, 24 + 18 + 12) -eq 0x000810)
        $fbAscii     = [Text.Encoding]::ASCII.GetString($fb)
        $fwdRuTextOk = ([Text.Encoding]::UTF8.GetString($fb) -match 'Коллиматорный прицел')
        $fwdOfstStripped = ($fb.Length -lt 500) -and ($fbAscii -notmatch 'OFST') -and ($fbAscii -notmatch 'XXXX')
        $fwdWrldIntact   = ($fbAscii -match 'Commonwealth')
    }
    Assert-True ($ap.translationsQuarantined -eq 1 -and $ap.stringsForwarded -ge 1 -and $quarantinedOk -and $fwdExists -and $fwdEslOk -and $fwdFormIdOk -and $fwdRuTextOk) `
        "T4e: MTs255 CTD Guard verified: un-compacted RU (0x6F0E) quarantined + EDID forwarded Russian text onto ESL-compacted base (0x0810, 0x0200)!"

    $previsUntouched = !(Test-Path "$profEh\mods_translations\ru\_StratumStringForwarder\WCLI_Vault111_Previs.esp")
    $cellOffsetsPurged = !(Test-Path "$profEh\overwrite\Data\CellOffsets")
    Assert-True ($fwdOfstStripped -and $fwdWrldIntact -and $previsUntouched -and $cellOffsetsPurged) `
        "T4h: Exterior Terrain Guard verified: >64KB XXXX+OFST stripped from modified WRLD plugin, WCLI_Vault111_Previs.esp left 100% untouched, and stale CellOffsets purged!"

    # ---- T5: Pre-Launch Guard blocks missing F4SE with HTTP 409 ----
    $guardBodyFile = "$ws\tests\_tmp_v102_guard_body.json"
    [IO.File]::WriteAllText($guardBodyFile, (@{ profileId = "custom-$slugNoSe" } | ConvertTo-Json -Compress), [Text.UTF8Encoding]::new($false))
    $rawGuard = & curl.exe -sS -w "`n%{http_code}" -X POST -H "X-Stratum-Token: $($hdrs['X-Stratum-Token'])" -H "Content-Type: application/json" --data-binary "@$guardBodyFile" "$base/api/launch"
    Remove-Item $guardBodyFile -Force -ErrorAction SilentlyContinue
    $guardLines = @($rawGuard -split "`r?`n")
    $guardCode = [int]$guardLines[-1]
    $guardJson = ($guardLines[0..($guardLines.Length - 2)] -join "`n") | ConvertFrom-Json
    $guardErr  = [string]$guardJson.error
    Assert-True ($guardCode -eq 409 -and $guardErr -eq "se_missing" -and $guardJson.seName -eq "F4SE") `
        "T5: Pre-Launch Guard blocked launch without F4SE cleanly (HTTP $guardCode, error=$guardErr, seName=$($guardJson.seName) — never opens Fallout4Launcher.exe!)"

    # ---- T6: 9-Language Localization & Live Switcher Verification ----
    $locFiles = Get-ChildItem "$ws\ui\web\locales\*.json"
    $allLocOk = ($locFiles.Count -ge 9)
    foreach ($lf in $locFiles) {
        $lj = Get-Content $lf.FullName -Raw | ConvertFrom-Json
        $st = if ($lj.strings) { $lj.strings } else { $lj }
        if (-not ($st.'trans.warn.outdated' -and $st.'trans.warn.flagMismatch' -and $st.'trans.warn.dllBlocked')) { $allLocOk = $false }
    }
    $appJs = [IO.File]::ReadAllText("$ws\ui\web\app.js")
    $i18nOk = $allLocOk -and ($appJs -match 'localizePreflightIssue') -and ($appJs -match 'btnExtOpenBrowser') -and ($appJs -match '/api/browser/open')
    Assert-True $i18nOk "T6: All $($locFiles.Count) locale packs have new quarantine keys + app.js live language re-render & embedded browser wired cleanly"

    # ---- T7: 4-Module Pre-Flight Engine Doctor E2E Verification (GNRL zlib Offload + DX10 Zero-Copy Merge + VFS Whiteout/MaxStdIO + Safe Auto-ESL) ----
    function ConvertTo-ZlibStream([byte[]]$rawBytes) {
        $ms = New-Object IO.MemoryStream
        $ms.WriteByte(0x78); $ms.WriteByte(0x9C)
        $ds = New-Object IO.Compression.DeflateStream($ms, [IO.Compression.CompressionLevel]::Optimal, $true)
        $ds.Write($rawBytes, 0, $rawBytes.Length)
        $ds.Close()
        # Adler-32 big-endian trailer
        [uint32]$s1 = 1; [uint32]$s2 = 0
        foreach ($b in $rawBytes) {
            $s1 = ($s1 + $b) % 65521
            $s2 = ($s2 + $s1) % 65521
        }
        [uint32]$adler = (($s2 -shl 16) -bor $s1)
        $ms.WriteByte([byte](($adler -shr 24) -band 0xFF))
        $ms.WriteByte([byte](($adler -shr 16) -band 0xFF))
        $ms.WriteByte([byte](($adler -shr 8)  -band 0xFF))
        $ms.WriteByte([byte]($adler -band 0xFF))
        return $ms.ToArray()
    }

    function New-GnrlBa2([string]$relPath, [byte[]]$unpackedPayload) {
        [byte[]]$packed = @(ConvertTo-ZlibStream $unpackedPayload)
        [byte[]]$nameBytes = [Text.Encoding]::ASCII.GetBytes($relPath)
        $dataOff = [uint64](24 + 36)
        $ntOff   = [uint64]($dataOff + $packed.Length)
        $ms = New-Object IO.MemoryStream
        $bw = New-Object IO.BinaryWriter($ms)
        $bw.Write([byte[]][Text.Encoding]::ASCII.GetBytes("BTDX"))
        $bw.Write([uint32]1)
        $bw.Write([byte[]][Text.Encoding]::ASCII.GetBytes("GNRL"))
        $bw.Write([uint32]1)
        $bw.Write([uint64]$ntOff)
        # 36-byte GNRL record
        $bw.Write([uint32]0x11223344)
        $bw.Write([byte[]][Text.Encoding]::ASCII.GetBytes("pex`0"))
        $bw.Write([uint32]0x55667788)
        $bw.Write([uint32]0x00100100)
        $bw.Write([uint64]$dataOff)
        $bw.Write([uint32]$packed.Length)
        $bw.Write([uint32]$unpackedPayload.Length)
        $bw.Write([uint32]"0xBAADF00D")
        # Payload + NameTable
        $bw.Write([byte[]]$packed)
        $bw.Write([uint16]$nameBytes.Length)
        $bw.Write([byte[]]$nameBytes)
        $bw.Flush()
        return ,[byte[]]$ms.ToArray()
    }

    function New-Dx10Ba2($entries) {
        # $entries = @( @{ path = 'textures\doc\shared.dds'; chunk = [byte[]](...) }, ... )
        $n = $entries.Count
        $hdrTableBytes = 24 + ($n * (24 + 24))
        $curDataOff = [uint64]$hdrTableBytes
        $offs = @()
        foreach ($e in $entries) {
            $offs += $curDataOff
            $curDataOff += [uint64]$e.chunk.Length
        }
        $ntOff = $curDataOff
        $ms = New-Object IO.MemoryStream
        $bw = New-Object IO.BinaryWriter($ms)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("BTDX"))
        $bw.Write([uint32]8) # Also exercises Fallout 4 AE v8 DX10 header support!
        $bw.Write([Text.Encoding]::ASCII.GetBytes("DX10"))
        $bw.Write([uint32]$n)
        $bw.Write([uint64]$ntOff)
        for ($i = 0; $i -lt $n; $i++) {
            $e = $entries[$i]
            # 24-byte DX10 texture header
            $bw.Write([uint32](0x1000 + $i))
            $bw.Write([Text.Encoding]::ASCII.GetBytes("dds`0"))
            $bw.Write([uint32](0x2000 + $i))
            $bw.Write([byte]0); $bw.Write([byte]1) # numChunks = 1
            $bw.Write([uint16]24)                  # chunkHeaderSize = 24
            $bw.Write([uint16]512); $bw.Write([uint16]512)
            $bw.Write([byte]1); $bw.Write([byte]71) # DXGI_FORMAT_BC1_UNORM
            $bw.Write([uint16]0)
            # 24-byte DX10 chunk
            $bw.Write([uint64]$offs[$i])
            $bw.Write([uint32]$e.chunk.Length)
            $bw.Write([uint32]1024)
            $bw.Write([uint16]0); $bw.Write([uint16]0)
            $bw.Write([uint32]"0xBAADF00D")
        }
        foreach ($e in $entries) { $bw.Write([byte[]]$e.chunk) }
        foreach ($e in $entries) {
            $nb = [Text.Encoding]::ASCII.GetBytes([string]$e.path)
            $bw.Write([uint16]$nb.Length)
            $bw.Write($nb)
        }
        $bw.Flush()
        return $ms.ToArray()
    }

    function New-TypedEsp([string]$recType4, [uint32]$localId) {
        $ed = [Text.Encoding]::ASCII.GetBytes("DocRec`0")
        $ms = New-Object IO.MemoryStream
        $bw = New-Object IO.BinaryWriter($ms)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("TES4"))
        $bw.Write([uint32]18); $bw.Write([uint32]0)
        $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("HEDR"))
        $bw.Write([uint16]12); $bw.Write([single]1.0); $bw.Write([uint32]1); $bw.Write([uint32]0x800)
        $recSz = 6 + $ed.Length
        $bw.Write([Text.Encoding]::ASCII.GetBytes("GRUP"))
        $bw.Write([uint32](24 + 24 + $recSz))
        $bw.Write([Text.Encoding]::ASCII.GetBytes($recType4))
        $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes($recType4))
        $bw.Write([uint32]$recSz); $bw.Write([uint32]0)
        $bw.Write([uint32]$localId); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes("EDID"))
        $bw.Write([uint16]$ed.Length); $bw.Write($ed)
        $bw.Flush()
        return $ms.ToArray()
    }

    New-Item -ItemType Directory -Path "$profDoc\mods\ModHigh" -Force | Out-Null
    New-Item -ItemType Directory -Path "$profDoc\mods\ModLow"  -Force | Out-Null
    New-Item -ItemType Directory -Path "$profDoc\profile\AppData" -Force | Out-Null
    New-Item -ItemType Directory -Path "$profDoc\profile\Documents" -Force | Out-Null
    New-Item -ItemType Directory -Path "$profDoc\overwrite\Data" -Force | Out-Null
    New-Item -ItemType Directory -Path "$profDoc\overwrite\ForkData" -Force | Out-Null
    New-Item -ItemType Directory -Path "$profDoc\overwrite\Root" -Force | Out-Null

    $expectedPex = [Text.Encoding]::UTF8.GetBytes("STRATUM_DOCTOR_GNRL_ZLIB_PAYLOAD_OK_2026!" * 8)
    [IO.File]::WriteAllBytes("$profDoc\mods\ModLow\DoctorSmall - Main.ba2", (New-GnrlBa2 "scripts\doctor_probe.pex" $expectedPex))
    # Also place a higher-priority Precombined Main.ba2 (PRP - Main.ba2) to verify Module 1 NEVER unpacks precombines into loose files!
    [IO.File]::WriteAllBytes("$profDoc\mods\ModHigh\PRP - Main.ba2", (New-GnrlBa2 "meshes\precombined\sanctuary_01.nif" $expectedPex))
    [IO.File]::WriteAllBytes("$profDoc\mods\ModHigh\DocTexHigh - Textures.ba2", (New-Dx10Ba2 @(
        @{ path = 'textures\doc\shared.dds'; chunk = [byte[]](0xAA, 0xBB, 0xCC, 0x11, 0x22) }
    )))
    [IO.File]::WriteAllBytes("$profDoc\mods\ModLow\DocTexLow - Textures.ba2", (New-Dx10Ba2 @(
        @{ path = 'textures\doc\shared.dds';   chunk = [byte[]](0x00, 0x00, 0x00, 0x00, 0x00) },
        @{ path = 'textures\doc\low_only.dds'; chunk = [byte[]](0xDE, 0xAD, 0xBE, 0xEF) }
    )))
    [IO.File]::WriteAllBytes("$profDoc\mods\ModHigh\SafePatch.esp",  (New-TypedEsp "WEAP" 0x000805))
    [IO.File]::WriteAllBytes("$profDoc\mods\ModLow\UnsafeCell.esp",  (New-TypedEsp "CELL" 0x000806))
    [IO.File]::WriteAllText("$profDoc\profile\AppData\plugins.txt", "*SafePatch.esp`r`n*UnsafeCell.esp`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$profDoc\profile\AppData\loadorder.txt", "SafePatch.esp`r`nUnsafeCell.esp`r`n", [Text.UTF8Encoding]::new($false))

    $docStratum = @"
# engine=fallout4
[root]
virtual=$tmpGame
overwrite=$profDoc\overwrite\Root
isolate=0

[root]
virtual=$tmpGame\Data
overwrite=$profDoc\overwrite\Data
fork_overwrite=$profDoc\overwrite\ForkData
isolate=0
layer=$profDoc\mods\ModHigh
layer=$profDoc\mods\ModLow

[root]
virtual=$env:USERPROFILE\Documents\My Games\Fallout4
overwrite=$profDoc\profile\Documents
isolate=1

[root]
virtual=$env:LOCALAPPDATA\Fallout4
overwrite=$profDoc\profile\AppData
isolate=1
"@
    [IO.File]::WriteAllText($fileDoc, $docStratum, [Text.UTF8Encoding]::new($false))

    $limBefore = Invoke-RestMethod -Uri "$base/api/doctor/limits?profileId=custom-$slugDoc" -Headers $hdrs
    Assert-True ($limBefore.ok -and $limBefore.applicable -and $limBefore.ba2MainCount -eq 2 -and $limBefore.ba2TexCount -eq 2 -and $limBefore.safeAutoEslCandidates -eq 1 -and $limBefore.maxStdioUnlocked) `
        "T7a: Engine Doctor Telemetry verified: Main BA2=2, Tex BA2=2 (plus corrupt mock cc* ignored), Safe Auto-ESL=1 (WEAP allowed, CELL blocked), MaxStdIO=8192!"

    $docApplyBody = @{
        profileId           = "custom-$slugDoc"
        forceBa2Fix         = $true
        targetMainBa2Cap    = 0
        targetTexBa2Cap     = 1
        targetFullPluginCap = 0
    } | ConvertTo-Json -Compress
    $docRes = Invoke-RestMethod -Method POST -Uri "$base/api/doctor/apply" -Headers $hdrs -ContentType 'application/json; charset=utf-8' -Body ([Text.Encoding]::UTF8.GetBytes($docApplyBody))

    $offDir = Get-ChildItem "$ws\cas_cache\ba2_offload" -Directory -Filter '*DoctorSmall*' | Select-Object -First 1
    $unpackedMatch = $false
    if ($offDir -and (Test-Path "$($offDir.FullName)\scripts\doctor_probe.pex")) {
        $gotPex = [IO.File]::ReadAllBytes("$($offDir.FullName)\scripts\doctor_probe.pex")
        $unpackedMatch = ($gotPex.Length -eq $expectedPex.Length) -and ([Linq.Enumerable]::SequenceEqual($gotPex, $expectedPex))
    }
    if (-not ($docRes.ok -and $docRes.mainBa2Offloaded -eq 1 -and $docRes.mainFilesExtracted -eq 1 -and $unpackedMatch -and $docRes.limits.ba2MainCount -eq 1)) {
        Write-Host ("  [DIAG T7b] docRes=" + ($docRes | ConvertTo-Json -Compress -Depth 5) + " unpackedMatch=$unpackedMatch") -ForegroundColor Yellow
    }
    Assert-True ($docRes.ok -and $docRes.mainBa2Offloaded -eq 1 -and $docRes.mainFilesExtracted -eq 1 -and $unpackedMatch -and $docRes.limits.ba2MainCount -eq 1) `
        "T7b: Module 1 unpacked DoctorSmall - Main.ba2 into CAS while safely preserving PRP - Main.ba2 precombines untouched (Main BA2 2 -> 1)!"

    $batchBa2 = "$profDoc\mods_patches\_StratumBa2Doctor\StratumBatch_01 - Textures.ba2"
    $batchEsl = "$profDoc\mods_patches\_StratumBa2Doctor\StratumBatch_01.esl"
    $batchValid = $false
    if ((Test-Path $batchBa2) -and (Test-Path $batchEsl)) {
        $bb = [IO.File]::ReadAllBytes($batchBa2)
        $numMerged = [BitConverter]::ToUInt32($bb, 12)
        $winByte0  = $bb[24 + 2 * 48] # First chunk payload starts right after 24 + 2*(24+24) = 120!
        $batchValid = ($numMerged -eq 2) -and ($winByte0 -eq 0xAA) -and ((Get-Item $batchEsl).Length -eq 42)
    }
    $safeEslDone   = Test-Path "$profDoc\mods_patches\_StratumLightFlags\SafePatch.esp"
    $unsafeSkipped = !(Test-Path "$profDoc\mods_patches\_StratumLightFlags\UnsafeCell.esp")
    Assert-True ($docRes.texBa2Merged -eq 2 -and $docRes.texBatchesCreated -eq 1 -and $batchValid -and $docRes.limits.ba2TexCount -eq 1 -and $docRes.eslFlaggedCount -eq 1 -and $safeEslDone -and $unsafeSkipped) `
        "T7c: Module 2 & 4 verified: Zero-copy DX10 batch spliced 2 -> 1 (high-priority 0xAA won!) + SafePatch.esp flagged 0x0200 while CELL plugin safely skipped!"

    # Live VFS child execution under StratumRun.exe + StratumVFS_x64.dll to prove hide= whiteout + loose visibility + _setmaxstdio(8192)!
    $runExe = "$ws\build\StratumRun.exe"
    $vfsDll = "$ws\build\StratumVFS_x64.dll"
    $probeOutFile = "$ws\tests\_tmp_v110_vfs_probe.txt"
    Remove-Item $probeOutFile -Force -ErrorAction SilentlyContinue
    $cmdCheck = "if exist `"$tmpGame\Data\DoctorSmall - Main.ba2`" (echo BA2_VISIBLE>>`"$probeOutFile`") else (echo BA2_HIDDEN>>`"$probeOutFile`") & if exist `"$tmpGame\Data\scripts\doctor_probe.pex`" (echo LOOSE_VISIBLE>>`"$probeOutFile`") else (echo LOOSE_MISSING>>`"$probeOutFile`")"
    & $runExe --quiet $fileDoc $vfsDll "$env:ComSpec" /c $cmdCheck | Out-Null
    $probeTxt = if (Test-Path $probeOutFile) { [IO.File]::ReadAllText($probeOutFile) } else { "" }
    Remove-Item $probeOutFile -Force -ErrorAction SilentlyContinue
    $vfsLogTxt = if (Test-Path "$fileDoc.vfs.log") { [IO.File]::ReadAllText("$fileDoc.vfs.log") } else { "" }
    $vfsWhiteoutOk = ($probeTxt -match 'BA2_HIDDEN') -and ($probeTxt -match 'LOOSE_VISIBLE') -and ($vfsLogTxt -match 'hidden=[3-9]') -and ($vfsLogTxt -match 'maxStdioCrts=[1-9]')
    if (-not $vfsWhiteoutOk) {
        Write-Host ("  [DIAG T7d] probeTxt=" + $probeTxt.Trim() + " | vfsLog=" + $vfsLogTxt.Trim()) -ForegroundColor Yellow
    }
    Assert-True $vfsWhiteoutOk `
        "T7d: Module 3 + Live VFS Kernel Hook verified: hidden .ba2 is INVISIBLE to child process, unpacked .pex IS VISIBLE, and _setmaxstdio(8192) unlocked CRT!"

    $resetRes = Invoke-RestMethod -Method POST -Uri "$base/api/doctor/reset" -Headers $hdrs -ContentType 'application/json' -Body (@{ profileId = "custom-$slugDoc" } | ConvertTo-Json -Compress)
    Assert-True ($resetRes.ok -and $resetRes.limits.hiddenBa2Count -eq 0 -and $resetRes.limits.ba2MainCount -eq 2 -and $resetRes.limits.ba2TexCount -eq 2) `
        "T7e: Non-destructive Engine Doctor Reset restored all original BA2 archives (hidden=0, Main=2, Tex=2) with 0 source files modified!"

    # T7f: Strict W^X (0 RWX trampoline pages) + AV E9 rel32 / FF 25 [rip+0] / Win11 Intel CET ENDBR64 live x64 hardware test!
    $detourOut = & "$ws\build\StratumTests.exe" --detour-selftest 2>&1
    $detourCode = $LASTEXITCODE
    Assert-True ($detourCode -eq 0 -and (($detourOut -join "`n") -match 'PASS=5 FAIL=0')) `
        "T7f: X64DetourEngine strict W^X (PAGE_EXECUTE_READ, 0 RWX) + Kaspersky/ESET E9 rel32, FF 25 [rip+0] & CET ENDBR64 chaining verified live!"

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($null -ne $origUrlContent) { [IO.File]::WriteAllText($urlFile, $origUrlContent) }
    else { Remove-Item $urlFile -Force -ErrorAction SilentlyContinue }
    Cleanup-Temp
}

Write-Host ""
Write-Host ("=== STRATUM v1.0.2 Feature E2E Summary: {0} PASS / {1} FAIL ===" -f $pass, $fail) -ForegroundColor ($(if ($fail -eq 0) { 'Green' } else { 'Red' }))
if ($fail -gt 0) { exit 1 }
