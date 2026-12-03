$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$ws = 'D:\StratumWorkspace'
$uiExe = Join-Path $ws 'build\StratumUI.exe'
$runExe = Join-Path $ws 'build\StratumRun.exe'
$vfsDll = Join-Path $ws 'build\StratumVFS_x64.dll'
$probeExe = Join-Path $ws 'build\Fo4ChildProbe.exe'
$urlFile = Join-Path $ws 'ui\server_url.txt'

$pass = 0
$fail = 0
function Assert-True($cond, $msg) {
    if ($cond) { Write-Host "[PASS] $msg" -ForegroundColor Green; $script:pass++ }
    else       { Write-Host "[FAIL] $msg" -ForegroundColor Red;   $script:fail++ }
}

Write-Host "=== STRATUM Runtime Guard, Auto-SE Installer & Native Bannerlord E2E Suite ==="

$tmpRoot = Join-Path $ws 'tests\_tmp_rg_bl'
if (Test-Path $tmpRoot) { Remove-Item $tmpRoot -Recurse -Force }
New-Item -ItemType Directory -Path $tmpRoot -Force | Out-Null

if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
$dl = (Get-Date).AddSeconds(12)
while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
if (!(Test-Path $urlFile)) {
    try { $uiProc.Kill() } catch {}
    throw "StratumUI --server-only failed to bind"
}
$uri = [Uri]((Get-Content $urlFile -Raw).Trim())
$baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
$hdr = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

$createdProfiles = @()
$mockJob = $null

try {
    # ---------------- T1: Real Fallout 4 Pre-Flight ----------------
    $pfFo4 = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-nexus_fallout4_5atq9t" -Headers $hdr
    Assert-True ($pfFo4.gameVersion -eq '1.10.163.0' -and $pfFo4.seName -eq 'F4SE' -and $pfFo4.seLocation -ne 'missing' -and $pfFo4.seMatchesGame -eq $true -and $pfFo4.readyToLaunch -eq $true) `
        "T1: Live Fallout 4 preflight (v$($pfFo4.gameVersion), $($pfFo4.seName)@$($pfFo4.seLocation), plugins=$($pfFo4.sePluginCount), ready=$($pfFo4.readyToLaunch))"

    # ---------------- T2: Real Skyrim SE Pre-Flight ----------------
    $pfSse = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-nexus_skyrimse_uywu1v" -Headers $hdr
    Assert-True ($pfSse.gameVersion -eq '1.6.1170.0' -and $pfSse.seName -eq 'SKSE64' -and $pfSse.seTargetGameVersion -eq '1.6.1170' -and $pfSse.seMatchesGame -eq $true -and $pfSse.addressLibVersion -eq '1.6.1170' -and $pfSse.readyToLaunch -eq $true) `
        "T2: Live Skyrim SE preflight (v$($pfSse.gameVersion), $($pfSse.seName) target=$($pfSse.seTargetGameVersion), addrLib=$($pfSse.addressLibVersion), ready=$($pfSse.readyToLaunch))"

    # ---------------- T3: Real Cyberpunk 2077 Semantic ProductVersion Pre-Flight ----------------
    $pfCp = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-nexus_cyberpunk2077_iszwwe" -Headers $hdr
    Assert-True ($pfCp.gameVersion -eq '2.5' -and $pfCp.collectionGameVersion -eq '2.5' -and $pfCp.seName -eq 'RED4ext' -and $pfCp.seLocation -eq 'vfs_layer' -and $pfCp.readyToLaunch -eq $true) `
        "T3: Live Cyberpunk 2077 preflight (semantic v$($pfCp.gameVersion) vs col=$($pfCp.collectionGameVersion), $($pfCp.seName)@$($pfCp.seLocation), ready=$($pfCp.readyToLaunch))"

    # ---------------- T4: Missing & Mismatched SE Detection ----------------
    $fo4MockGame = Join-Path $tmpRoot 'MockFO4_163'
    New-Item -ItemType Directory -Path "$fo4MockGame\Data" -Force | Out-Null
    Copy-Item $probeExe "$fo4MockGame\Fallout4.exe" -Force
    New-Item -ItemType File -Path "$fo4MockGame\steam_api64.dll" -Force | Out-Null

    $fo4Slug = '_test_rg_fo4_se'
    $fo4ProfDir = Join-Path $ws "profiles\$fo4Slug"
    $fo4StratPath = Join-Path $ws "profiles\$fo4Slug.stratum"
    $createdProfiles += @($fo4ProfDir, $fo4StratPath)
    if (Test-Path $fo4ProfDir) { Remove-Item $fo4ProfDir -Recurse -Force }
    if (Test-Path $fo4StratPath) { Remove-Item $fo4StratPath -Force }

    $crFo4 = Invoke-RestMethod "$baseUrl/api/engines/create-profile" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        engineId = 'fallout4'; gameDir = $fo4MockGame; profileName = $fo4Slug
    } | ConvertTo-Json)
    # Add a fake F4SE plugin layer so SE is required!
    $fakePlugMod = Join-Path $fo4ProfDir 'mods\BuffoutTest'
    New-Item -ItemType Directory -Path "$fakePlugMod\F4SE\Plugins" -Force | Out-Null
    [IO.File]::WriteAllText("$fakePlugMod\F4SE\Plugins\BuffoutTest.dll", "DLL")
    $sLines = [System.Collections.Generic.List[string]]@(Get-Content $fo4StratPath)
    for ($li = 0; $li -lt $sLines.Count; $li++) {
        if ($sLines[$li] -eq "virtual=$fo4MockGame\Data") {
            for ($lj = $li + 1; $lj -lt $sLines.Count; $lj++) {
                if ($sLines[$lj] -eq 'isolate=0') { $sLines.Insert($lj + 1, "layer=$fakePlugMod"); break }
            }
            break
        }
    }
    [IO.File]::WriteAllLines($fo4StratPath, $sLines, [Text.UTF8Encoding]::new($false))

    $pfMiss = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-$fo4Slug" -Headers $hdr
    $hasSeMissing = @($pfMiss.issues | Where-Object { $_.code -eq 'SE_MISSING' -and $_.action -eq 'install_se' }).Count -gt 0
    Assert-True ($pfMiss.seLocation -eq 'missing' -and $pfMiss.seRequired -eq $true -and $pfMiss.readyToLaunch -eq $false -and $hasSeMissing) `
        "T4a: Missing F4SE blocked launch cleanly with SE_MISSING + install_se action"

    # Drop mismatched NG f4se_1_10_984.dll into game root and check SE_VERSION_MISMATCH
    [IO.File]::WriteAllText("$fo4MockGame\f4se_loader.exe", "FAKE")
    [IO.File]::WriteAllText("$fo4MockGame\f4se_1_10_984.dll", "FAKE")
    $pfMis = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-$fo4Slug" -Headers $hdr
    $hasMis = @($pfMis.issues | Where-Object { $_.code -eq 'SE_VERSION_MISMATCH' -and $_.action -eq 'install_se' }).Count -gt 0
    Assert-True ($pfMis.seTargetGameVersion -eq '1.10.984' -and $pfMis.seMatchesGame -eq $false -and $pfMis.readyToLaunch -eq $false -and $hasMis) `
        "T4b: Mismatched F4SE (1.10.984 vs 1.10.163.0) caught with SE_VERSION_MISMATCH"
    Remove-Item "$fo4MockGame\f4se_loader.exe","$fo4MockGame\f4se_1_10_984.dll" -Force

    # ---------------- T5: 1-Click Auto-Install SE via Mock Nexus Server ----------------
    $seZipSrc = Join-Path $tmpRoot 'se_pkg_src\f4se_0_6_23'
    New-Item -ItemType Directory -Path "$seZipSrc\Data\Scripts" -Force | Out-Null
    Copy-Item "$env:SystemRoot\System32\cmd.exe" "$seZipSrc\f4se_loader.exe" -Force
    [IO.File]::WriteAllText("$seZipSrc\f4se_1_10_163.dll", "F4SE_RUNTIME_163")
    [IO.File]::WriteAllText("$seZipSrc\Data\Scripts\F4SE.pex", "PEX_SCRIPT")
    $seZipPath = Join-Path $tmpRoot 'f4se_0_6_23.zip'
    Compress-Archive -Path (Join-Path $tmpRoot 'se_pkg_src\f4se_0_6_23') -DestinationPath $seZipPath -Force

    $mockPort = 48196
    $mockJob = Start-Job -ScriptBlock {
        param($mPort, $zipPath)
        $l = [System.Net.HttpListener]::new()
        $l.Prefixes.Add("http://127.0.0.1:$mPort/")
        $l.Start()
        try {
            for ($reqN = 0; $reqN -lt 6; $reqN++) {
                $ctx = $l.GetContext()
                $p = $ctx.Request.Url.AbsolutePath
                $res = $ctx.Response
                if ($p -match '/files\.json$') {
                    $json = @{
                        files = @(
                            @{ file_id = 999001; name = 'F4SE 0.7.2 (Next-Gen 1.10.984)'; file_name = 'f4se_0_07_02.7z'; version = '0.7.2'; category_name = 'MAIN'; is_primary = $true; uploaded_timestamp = 1730000000 },
                            @{ file_id = 253313; name = 'F4SE 0.6.23 (runtime 1.10.163)'; file_name = 'f4se_0_06_23.zip'; version = '0.6.23'; category_name = 'OLD_VERSION'; is_primary = $false; uploaded_timestamp = 1650000000 }
                        )
                    } | ConvertTo-Json -Depth 5
                    $bytes = [Text.Encoding]::UTF8.GetBytes($json)
                    $res.ContentType = 'application/json'
                    $res.OutputStream.Write($bytes, 0, $bytes.Length)
                } elseif ($p -match '/files/253313/download_link\.json$') {
                    $json = "[{`"URI`":`"http://127.0.0.1:$mPort/dl/f4se_0_6_23.zip`"}]"
                    $bytes = [Text.Encoding]::UTF8.GetBytes($json)
                    $res.ContentType = 'application/json'
                    $res.OutputStream.Write($bytes, 0, $bytes.Length)
                } elseif ($p -eq '/dl/f4se_0_6_23.zip') {
                    $bytes = [IO.File]::ReadAllBytes($zipPath)
                    $res.ContentType = 'application/zip'
                    $res.OutputStream.Write($bytes, 0, $bytes.Length)
                } else {
                    $res.StatusCode = 404
                }
                $res.Close()
            }
        } finally { $l.Stop() }
    } -ArgumentList $mockPort, $seZipPath
    Start-Sleep -Milliseconds 400

    $instRes = Invoke-RestMethod "$baseUrl/api/profile/install-se" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        profileId = "custom-$fo4Slug"
        installToGameRoot = $false
        customApiHost = "http://127.0.0.1:$mockPort"
    } | ConvertTo-Json)
    $pfAfter = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-$fo4Slug" -Headers $hdr
    $steamUntouched = -not (Test-Path "$fo4MockGame\f4se_loader.exe") -and -not (Test-Path "$fo4MockGame\f4se_1_10_163.dll")
    $pexMounted = (Get-Content $fo4StratPath -Raw) -match '_StratumScriptExtender\\Data'
    Assert-True ($instRes.ok -eq $true -and $instRes.fileId -eq 253313 -and $instRes.version -eq '0.6.23' -and $instRes.mountedInVfs -eq $true -and $steamUntouched -and $pexMounted -and $pfAfter.seLocation -eq 'vfs_layer' -and $pfAfter.seMatchesGame -eq $true -and $pfAfter.readyToLaunch -eq $true) `
        "T5: 1-Click Auto-SE picked exact 1.10.163 build (fid=$($instRes.fileId) v$($instRes.version)) over NG, mounted root+Data in VFS, Steam 100% spotless, preflight GREEN"

    # ---------------- T6: Ephemeral SE Loader Hardlink Staging via StratumRun.exe ----------------
    $runOut = & $runExe --quiet --wait-tree $fo4StratPath $vfsDll "$fo4MockGame\f4se_loader.exe" /c "if exist `"$fo4MockGame\f4se_1_10_163.dll`" (exit 0) else (exit 7)" 2>&1
    $runExit = $LASTEXITCODE
    $spotlessAfterRun = -not (Test-Path "$fo4MockGame\f4se_loader.exe") -and -not (Test-Path "$fo4MockGame\f4se_1_10_163.dll") -and -not (Test-Path "$fo4MockGame\.stratum_staged_root.txt")
    Assert-True ($runExit -eq 0 -and $spotlessAfterRun) `
        "T6: StratumRun staged VFS-only f4se_loader.exe + f4se_1_10_163.dll, verified live presence during run (exit=$runExit), and unstaged leaving Steam spotless"

    # ---------------- T7: Native Bannerlord Flagship in /api/engines ----------------
    $engResp = Invoke-RestMethod "$baseUrl/api/engines" -Headers $hdr
    $blEng = $engResp.engines | Where-Object { $_.engineId -eq 'bannerlord' } | Select-Object -First 1
    Assert-True ($null -ne $blEng -and $blEng.isFlagship -eq $true -and $blEng.loadOrderFormat -eq 'bannerlord_launcher_xml' -and $blEng.modsMountRel -eq 'Modules' -and $blEng.scriptExtenderName -eq 'BLSE') `
        "T7: Mount & Blade II: Bannerlord registered as Native Flagship (format=$($blEng.loadOrderFormat), SE=$($blEng.scriptExtenderName))"

    # ---------------- T8: End-to-End Bannerlord Autopilot + SubModule.xml Sort + CLR Unblock + LauncherData.xml ----------------
    $blGame = Join-Path $tmpRoot 'MockBannerlord'
    New-Item -ItemType Directory -Path "$blGame\bin\Win64_Shipping_Client","$blGame\Modules\Native","$blGame\Modules\SandBoxCore","$blGame\Modules\Sandbox","$blGame\Modules\StoryMode" -Force | Out-Null
    Copy-Item $probeExe "$blGame\bin\Win64_Shipping_Client\Bannerlord.exe" -Force
    New-Item -ItemType File -Path "$blGame\bin\Win64_Shipping_Client\steam_api64.dll" -Force | Out-Null
    [IO.File]::WriteAllText("$blGame\Modules\Native\Version.xml", '<Version><Singleplayer Value="v1.2.12.54620"/></Version>')
    [IO.File]::WriteAllText("$blGame\Modules\Native\SubModule.xml", '<Module><Name value="Native"/><Id value="Native"/><Version value="v1.2.12"/><Official value="true"/></Module>')
    [IO.File]::WriteAllText("$blGame\Modules\SandBoxCore\SubModule.xml", '<Module><Name value="SandBox Core"/><Id value="SandBoxCore"/><Version value="v1.2.12"/><Official value="true"/><DependedModules><DependedModule Id="Native"/></DependedModules></Module>')
    [IO.File]::WriteAllText("$blGame\Modules\Sandbox\SubModule.xml", '<Module><Name value="Sandbox"/><Id value="Sandbox"/><Version value="v1.2.12"/><Official value="true"/><DependedModules><DependedModule Id="Native"/><DependedModule Id="SandBoxCore"/></DependedModules></Module>')
    [IO.File]::WriteAllText("$blGame\Modules\StoryMode\SubModule.xml", '<Module><Name value="StoryMode"/><Id value="StoryMode"/><Version value="v1.2.12"/><Official value="true"/><DependedModules><DependedModule Id="Native"/><DependedModule Id="SandBoxCore"/><DependedModule Id="Sandbox"/></DependedModules></Module>')

    $blSlug = '_test_bannerlord_e2e'
    $blProfDir = Join-Path $ws "profiles\$blSlug"
    $blStratPath = Join-Path $ws "profiles\$blSlug.stratum"
    $createdProfiles += @($blProfDir, $blStratPath)
    if (Test-Path $blProfDir) { Remove-Item $blProfDir -Recurse -Force }
    if (Test-Path $blStratPath) { Remove-Item $blStratPath -Force }

    $crBl = Invoke-RestMethod "$baseUrl/api/engines/create-profile" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        engineId = 'bannerlord'; gameDir = $blGame; profileName = $blSlug
    } | ConvertTo-Json)

    # Create 6 realistic Bannerlord mods in intentionally SCRAMBLED order + nested Modules\ + naked SubModule.xml + NTFS Zone.Identifier lock!
    $mods = "$blProfDir\mods"
    New-Item -ItemType Directory -Path "$mods\01_ImprovedGarrisons\ImprovedGarrisons\bin\Win64_Shipping_Client" -Force | Out-Null
    [IO.File]::WriteAllText("$mods\01_ImprovedGarrisons\ImprovedGarrisons\SubModule.xml", '<Module><Name value="Improved Garrisons"/><Id value="ImprovedGarrisons"/><Version value="v4.1.2"/><DependedModules><DependedModule Id="Native"/><DependedModule Id="Diplomacy"/></DependedModules></Module>')
    [IO.File]::WriteAllText("$mods\01_ImprovedGarrisons\ImprovedGarrisons\bin\Win64_Shipping_Client\ImprovedGarrisons.dll", "CLR_DLL")

    # Naked module (SubModule.xml at root!)
    New-Item -ItemType Directory -Path "$mods\02_Diplomacy\bin\Win64_Shipping_Client" -Force | Out-Null
    [IO.File]::WriteAllText("$mods\02_Diplomacy\SubModule.xml", '<Module><Name value="Diplomacy"/><Id value="Diplomacy"/><Version value="v1.2.13"/><DependedModules><DependedModule Id="Sandbox"/><DependedModule Id="Bannerlord.MBOptionScreen"/></DependedModules></Module>')
    [IO.File]::WriteAllText("$mods\02_Diplomacy\bin\Win64_Shipping_Client\Bannerlord.Diplomacy.dll", "CLR_DLL")

    # MCM
    New-Item -ItemType Directory -Path "$mods\03_MCM\Bannerlord.MBOptionScreen\bin\Win64_Shipping_Client" -Force | Out-Null
    [IO.File]::WriteAllText("$mods\03_MCM\Bannerlord.MBOptionScreen\SubModule.xml", '<Module><Name value="MCM v5"/><Id value="Bannerlord.MBOptionScreen"/><Version value="v5.10.1"/><DependedModules><DependedModule Id="Bannerlord.ButterLib"/></DependedModules></Module>')
    [IO.File]::WriteAllText("$mods\03_MCM\Bannerlord.MBOptionScreen\bin\Win64_Shipping_Client\MCMv5.dll", "CLR_DLL")

    # ButterLib
    New-Item -ItemType Directory -Path "$mods\04_ButterLib\Bannerlord.ButterLib\bin\Win64_Shipping_Client" -Force | Out-Null
    [IO.File]::WriteAllText("$mods\04_ButterLib\Bannerlord.ButterLib\SubModule.xml", '<Module><Name value="ButterLib"/><Id value="Bannerlord.ButterLib"/><Version value="v2.9.10"/><DependedModules><DependedModule Id="Bannerlord.Harmony"/></DependedModules></Module>')
    [IO.File]::WriteAllText("$mods\04_ButterLib\Bannerlord.ButterLib\bin\Win64_Shipping_Client\Bannerlord.ButterLib.dll", "CLR_DLL")

    # Harmony wrapped inside Modules\ + locked with real NTFS :Zone.Identifier ADS!
    New-Item -ItemType Directory -Path "$mods\05_Harmony\Modules\Bannerlord.Harmony\bin\Win64_Shipping_Client" -Force | Out-Null
    [IO.File]::WriteAllText("$mods\05_Harmony\Modules\Bannerlord.Harmony\SubModule.xml", '<Module><Name value="Harmony"/><Id value="Bannerlord.Harmony"/><Version value="v2.3.3"/></Module>')
    $harmDll = "$mods\05_Harmony\Modules\Bannerlord.Harmony\bin\Win64_Shipping_Client\0Harmony.dll"
    [IO.File]::WriteAllText($harmDll, "CLR_HARMONY_DLL")
    Set-Content -Path $harmDll -Stream 'Zone.Identifier' -Value "[ZoneTransfer]`r`nZoneId=3"

    # BLSE (Game Root!)
    New-Item -ItemType Directory -Path "$mods\06_BLSE\bin\Win64_Shipping_Client" -Force | Out-Null
    Copy-Item "$env:SystemRoot\System32\cmd.exe" "$mods\06_BLSE\bin\Win64_Shipping_Client\Bannerlord.BLSE.Standalone.exe" -Force
    [IO.File]::WriteAllText("$mods\06_BLSE\bin\Win64_Shipping_Client\Bannerlord.BLSE.Shared.dll", "BLSE_SHARED")

    # Confirm preflight detects the NTFS Zone.Identifier lock BEFORE autopilot!
    $pfBlPre = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-$blSlug" -Headers $hdr
    Assert-True ($pfBlPre.gameVersion -eq '1.2.12.54620' -and $pfBlPre.bannerlordBlockedDllCount -eq 1) `
        "T8a: Bannerlord preflight read Version.xml (v$($pfBlPre.gameVersion)) & detected locked .NET CLR DLL (Zone.Identifier count=$($pfBlPre.bannerlordBlockedDllCount))"

    # Run Collection Autopilot on Bannerlord!
    $autoBl = Invoke-RestMethod "$baseUrl/api/nexus/collection/apply-manifest" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        profileId = "custom-$blSlug"
    } | ConvertTo-Json)

    $blStratRaw = Get-Content $blStratPath -Raw
    $loXmlPath = "$blProfDir\profile\Documents\Configs\LauncherData.xml"
    $loResp = Invoke-RestMethod "$baseUrl/api/load-order?profileId=custom-$blSlug" -Headers $hdr
    $ids = @($loResp.entries | ForEach-Object { $_.name })
    $orderStr = $ids -join ' -> '

    $idxHarm = [Array]::IndexOf($ids, 'Bannerlord.Harmony')
    $idxButt = [Array]::IndexOf($ids, 'Bannerlord.ButterLib')
    $idxMcm  = [Array]::IndexOf($ids, 'Bannerlord.MBOptionScreen')
    $idxNat  = [Array]::IndexOf($ids, 'Native')
    $idxSbx  = [Array]::IndexOf($ids, 'Sandbox')
    $idxDip  = [Array]::IndexOf($ids, 'Diplomacy')
    $idxIG   = [Array]::IndexOf($ids, 'ImprovedGarrisons')

    $orderExact = ($idxHarm -ge 0) -and ($idxHarm -lt $idxButt) -and ($idxButt -lt $idxMcm) -and ($idxMcm -lt $idxNat) -and ($idxNat -lt $idxSbx) -and ($idxSbx -lt $idxDip) -and ($idxDip -lt $idxIG)
    $harmUnwrapped = $blStratRaw -match '05_Harmony\\Modules'
    $dipWrapped = $blStratRaw -match '_blwrap_Diplomacy'
    $blseRooted = $blStratRaw -match '06_BLSE'
    $pfBlPost = Invoke-RestMethod "$baseUrl/api/profile/preflight?profile=custom-$blSlug" -Headers $hdr

    Assert-True ($autoBl.ok -eq $true -and $harmUnwrapped -and $dipWrapped -and $blseRooted -and (Test-Path $loXmlPath) -and $orderExact -and $pfBlPost.bannerlordBlockedDllCount -eq 0 -and $pfBlPost.seLocation -eq 'vfs_layer' -and $pfBlPost.readyToLaunch -eq $true) `
        "T8b: Bannerlord Autopilot unwrapped Modules\, wrapped naked Diplomacy, unblocked CLR DLLs, mounted BLSE, and sorted LauncherData.xml: [$orderStr]"

    # T8c: Live StratumRun ephemeral BLSE staging in bin\Win64_Shipping_Client!
    $blRunOut = & $runExe --quiet --wait-tree $blStratPath $vfsDll "$blGame\bin\Win64_Shipping_Client\Bannerlord.BLSE.Standalone.exe" /c "if exist `"$blGame\bin\Win64_Shipping_Client\Bannerlord.BLSE.Shared.dll`" (exit 0) else (exit 7)" 2>&1
    $blRunExit = $LASTEXITCODE
    $blSteamSpotless = -not (Test-Path "$blGame\bin\Win64_Shipping_Client\Bannerlord.BLSE.Standalone.exe") -and -not (Test-Path "$blGame\bin\Win64_Shipping_Client\Bannerlord.BLSE.Shared.dll") -and -not (Test-Path "$blGame\.stratum_staged_root.txt")
    Assert-True ($blRunExit -eq 0 -and $blSteamSpotless) `
        "T8c: StratumRun ephemerally staged BLSE into bin\Win64_Shipping_Client, verified live presence during run (exit=$blRunExit), and left Steam Bannerlord spotless!"
}
finally {
    try { $uiProc.Kill() } catch {}
    if ($mockJob) { try { Stop-Job $mockJob -ErrorAction SilentlyContinue; Remove-Job $mockJob -Force -ErrorAction SilentlyContinue } catch {} }
    foreach ($cp in $createdProfiles) {
        if (Test-Path $cp) { Remove-Item $cp -Recurse -Force -ErrorAction SilentlyContinue }
    }
    if (Test-Path $tmpRoot) { Remove-Item $tmpRoot -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ""
Write-Host "SUMMARY: $pass PASS, $fail FAIL"
if ($fail -gt 0) { exit 1 }
exit 0
