$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$ws = 'D:\StratumWorkspace'
$uiExe = Join-Path $ws 'build\StratumUI.exe'
$runExe = Join-Path $ws 'build\StratumRun.exe'
$vfsDll = Join-Path $ws 'build\StratumVFS_x64.dll'
$urlFile = Join-Path $ws 'ui\server_url.txt'

$pass = 0
$fail = 0
function Assert-True($cond, $msg) {
    if ($cond) { Write-Host "[PASS] $msg" -ForegroundColor Green; $script:pass++ }
    else       { Write-Host "[FAIL] $msg" -ForegroundColor Red;   $script:fail++ }
}

Write-Host "=== STRATUM Native Wabbajack (.wabbajack) + Octodiff + CDN E2E Suite ==="

$tmpRoot = Join-Path $ws 'tests\_tmp_wj_e2e'
if (Test-Path $tmpRoot) { Remove-Item $tmpRoot -Recurse -Force }
New-Item -ItemType Directory -Path "$tmpRoot\mock_sse\Data","$tmpRoot\mock_archives","$tmpRoot\wj_src" -Force | Out-Null

# 1. Mock clean Skyrim SE game folder
Copy-Item "$env:SystemRoot\System32\cmd.exe" "$tmpRoot\mock_sse\SkyrimSE.exe" -Force
$basisText = "HEADER_ORIGINAL_0123456789|OLD_MIDDLE_SECTION|TAIL_ORIGINAL_ABCDEF"
[IO.File]::WriteAllText("$tmpRoot\mock_sse\Data\BasisAsset.txt", $basisText, [Text.UTF8Encoding]::new($false))

# 2. Build REAL Octodiff v1 binary delta ("OCTODELTA") patching BasisAsset.txt ->
#    "HEADER_ORIGINAL_0123456789|PATCHED_BY_STRATUM_OCTODIFF|TAIL_ORIGINAL_ABCDEF"
$ms = [IO.MemoryStream]::new()
$bw = [IO.BinaryWriter]::new($ms, [Text.Encoding]::UTF8)
$bw.Write([Text.Encoding]::ASCII.GetBytes("OCTODELTA"))
$bw.Write([byte]0x01)
$bw.Write("SHA1")                       # .NET BinaryWriter 7-bit length-prefixed string!
$bw.Write([int]20)
$bw.Write([byte[]](1..20))              # 20-byte expected SHA1 placeholder
$bw.Write([Text.Encoding]::ASCII.GetBytes(">>>"))
# CopyCommand (0x60): start=0, len=27 ("HEADER_ORIGINAL_0123456789|")
$bw.Write([byte]0x60); $bw.Write([int64]0); $bw.Write([int64]27)
# DataCommand (0x80): insert "PATCHED_BY_STRATUM_OCTODIFF"
$insBytes = [Text.Encoding]::ASCII.GetBytes("PATCHED_BY_STRATUM_OCTODIFF")
$bw.Write([byte]0x80); $bw.Write([int64]$insBytes.Length); $bw.Write($insBytes)
# CopyCommand (0x60): start=45, len=21 ("|TAIL_ORIGINAL_ABCDEF")
$bw.Write([byte]0x60); $bw.Write([int64]45); $bw.Write([int64]21)
$bw.Flush()
$octoPatchId = "patch_basis_octo_001"
[IO.File]::WriteAllBytes("$tmpRoot\wj_src\$octoPatchId", $ms.ToArray())
$bw.Dispose(); $ms.Dispose()

# 3. Create 3 mock mod archives: Nexus (.zip), HTTP (.zip), and Wabbajack CDN chunked (.zip split into 2 parts + definition.json.gz)
New-Item -ItemType Directory -Path "$tmpRoot\a_nexus","$tmpRoot\a_http","$tmpRoot\a_cdn" -Force | Out-Null
[IO.File]::WriteAllText("$tmpRoot\a_nexus\SkyUI_SE.esp", "NEXUS_SKYUI_ESP_PAYLOAD")
$nexusZip = "$tmpRoot\mock_archives\SkyUI_SE-12604-5-2SE.zip"
Compress-Archive -Path "$tmpRoot\a_nexus\*" -DestinationPath $nexusZip -Force

[IO.File]::WriteAllText("$tmpRoot\a_http\d3dx9_42.dll", "HTTP_ENGINE_FIXES_PRELOADER")
$httpZip = "$tmpRoot\mock_archives\EngineFixesPreloader.zip"
Compress-Archive -Path "$tmpRoot\a_http\*" -DestinationPath $httpZip -Force

[IO.File]::WriteAllText("$tmpRoot\a_cdn\CustomPatch.esp", "CDN_CHUNKED_PATCH_ESP")
$cdnZip = "$tmpRoot\mock_archives\CustomPatchCDN.zip"
Compress-Archive -Path "$tmpRoot\a_cdn\*" -DestinationPath $cdnZip -Force
$cdnBytes = [IO.File]::ReadAllBytes($cdnZip)
$half = [int][Math]::Floor($cdnBytes.Length / 2)
$cdnPart0 = $cdnBytes[0..($half - 1)]
$cdnPart1 = $cdnBytes[$half..($cdnBytes.Length - 1)]
$cdnDefJson = @{
    MungedName = "CustomPatchCDN.zip"
    Size = $cdnBytes.Length
    Parts = @(
        @{ Index = 0; Offset = 0; Size = $cdnPart0.Length },
        @{ Index = 1; Offset = $half; Size = $cdnPart1.Length }
    )
} | ConvertTo-Json -Depth 4
$gzMs = [IO.MemoryStream]::new()
$gz = [IO.Compression.GZipStream]::new($gzMs, [IO.Compression.CompressionMode]::Compress)
$defBytes = [Text.Encoding]::UTF8.GetBytes($cdnDefJson)
$gz.Write($defBytes, 0, $defBytes.Length)
$gz.Close()
$cdnDefGzBytes = $gzMs.ToArray()
$gzMs.Dispose()

$cdnDefGzFile = "$tmpRoot\mock_archives\cdn_def.json.gz"
$cdnPart0File = "$tmpRoot\mock_archives\cdn_part0.bin"
$cdnPart1File = "$tmpRoot\mock_archives\cdn_part1.bin"
[IO.File]::WriteAllBytes($cdnDefGzFile, $cdnDefGzBytes)
[IO.File]::WriteAllBytes($cdnPart0File, $cdnPart0)
[IO.File]::WriteAllBytes($cdnPart1File, $cdnPart1)

# 4. Inline & RemappedInline blobs inside .wabbajack package
$inlineModlistId = "inline_modlist_txt"
[IO.File]::WriteAllText("$tmpRoot\wj_src\$inlineModlistId", "+CustomPatch`r`n+SkyUI_SE`r`n-DisabledMod`r`n", [Text.UTF8Encoding]::new($false))

$inlinePluginsId = "inline_plugins_txt"
[IO.File]::WriteAllText("$tmpRoot\wj_src\$inlinePluginsId", "*SkyUI_SE.esp`r`n*CustomPatch.esp`r`n", [Text.UTF8Encoding]::new($false))

$remapIniId = "inline_remap_ini"
[IO.File]::WriteAllText("$tmpRoot\wj_src\$remapIniId",
    "[Paths]`r`nGameBack={--||GAME_PATH_MAGIC_BACK||--}`r`nGameFwd={--||GAME_PATH_MAGIC_FORWARD||--}`r`nMo2Back={--||MO2_PATH_MAGIC_BACK||--}`r`n",
    [Text.UTF8Encoding]::new($false))

# 5. Start Mock Server (serves Nexus REST, HTTP, Wabbajack CDN definition.json.gz + /parts/0,1, AND a 401 endpoint!)
$mockPort = 48198
$mockJob = Start-Job -ScriptBlock {
    param($mPort, $nexZip, $htZip, $defGzPath, $p0Path, $p1Path)
    $l = [System.Net.HttpListener]::new()
    $l.Prefixes.Add("http://127.0.0.1:$mPort/")
    $l.Start()
    $count401 = 0
    try {
        for ($i = 0; $i -lt 30; $i++) {
            $ctx = $l.GetContext()
            $p = $ctx.Request.Url.AbsolutePath
            $res = $ctx.Response
            if ($p -eq '/stop') { $res.StatusCode = 200; $res.Close(); break }
            elseif ($p -eq '/stat401') {
                $b = [Text.Encoding]::UTF8.GetBytes("$count401")
                $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -match '/mods/999401/') {
                $count401++
                $res.StatusCode = 401
                $b = [Text.Encoding]::UTF8.GetBytes('{"message":"Invalid API key"}')
                $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -match '/v1/games/skyrimspecialedition/mods/12604/files/35407/download_link\.json$') {
                $b = [Text.Encoding]::UTF8.GetBytes("[{`"URI`":`"http://127.0.0.1:$mPort/dl/nexus_skyui.zip`"}]")
                $res.ContentType = 'application/json'
                $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -eq '/dl/nexus_skyui.zip') {
                $b = [IO.File]::ReadAllBytes($nexZip); $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -eq '/dl/http_preloader.zip') {
                $b = [IO.File]::ReadAllBytes($htZip); $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -eq '/cdn/custompatch/definition.json.gz') {
                $b = [IO.File]::ReadAllBytes($defGzPath); $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -eq '/cdn/custompatch/parts/0') {
                $b = [IO.File]::ReadAllBytes($p0Path); $res.OutputStream.Write($b, 0, $b.Length)
            } elseif ($p -eq '/cdn/custompatch/parts/1') {
                $b = [IO.File]::ReadAllBytes($p1Path); $res.OutputStream.Write($b, 0, $b.Length)
            } else {
                $res.StatusCode = 404
            }
            $res.Close()
        }
    } finally { $l.Stop() }
} -ArgumentList $mockPort, $nexusZip, $httpZip, $cdnDefGzFile, $cdnPart0File, $cdnPart1File
Start-Sleep -Milliseconds 400

# 6. Write authentic Wabbajack `modlist` JSON and pack into `.wabbajack` ZIP!
$modlistObj = @{
    Name = "Stratum Test Wabbajack"
    Author = "STRATUM QA"
    Version = "1.0.0"
    Description = "E2E test modlist covering Nexus, HTTP, WabbajackCDN, GameFileSource, FromArchive, Octodiff PatchedFromArchive, InlineFile, RemappedInlineFile"
    WabbajackVersion = "3.7.5.0"
    GameType = "SkyrimSpecialEdition"
    Archives = @(
        @{
            Hash = "NEXUS_HASH_1=="
            Name = "SkyUI_SE-12604-5-2SE.zip"
            Size = (Get-Item $nexusZip).Length
            State = @{ '$type' = "NexusDownloader, Wabbajack.Lib"; GameName = "SkyrimSpecialEdition"; ModID = 12604; FileID = 35407; Name = "SkyUI"; Version = "5.2SE" }
        },
        @{
            Hash = "HTTP_HASH_2=="
            Name = "EngineFixesPreloader.zip"
            Size = (Get-Item $httpZip).Length
            State = @{ '$type' = "HttpDownloader, Wabbajack.Lib"; Url = "http://127.0.0.1:$mockPort/dl/http_preloader.zip" }
        },
        @{
            Hash = "CDN_HASH_3=="
            Name = "CustomPatchCDN.zip"
            Size = $cdnBytes.Length
            State = @{ '$type' = "WabbajackCDNDownloader+State, Wabbajack.Lib"; Url = "http://127.0.0.1:$mockPort/cdn/custompatch" }
        },
        @{
            Hash = "GAME_HASH_4=="
            Name = "BasisAsset.txt"
            Size = (Get-Item "$tmpRoot\mock_sse\Data\BasisAsset.txt").Length
            State = @{ '$type' = "GameFileSourceDownloader, Wabbajack.Lib"; Game = "SkyrimSpecialEdition"; GameFile = "Data\BasisAsset.txt"; GameVersion = "1.6.1170.0" }
        }
    )
    Directives = @(
        @{ '$type' = "FromArchive"; To = "mods\SkyUI_SE\SkyUI_SE.esp"; ArchiveHashPath = @("NEXUS_HASH_1==", "SkyUI_SE.esp"); Size = 23 },
        @{ '$type' = "FromArchive"; To = "mods\CustomPatch\CustomPatch.esp"; ArchiveHashPath = @("CDN_HASH_3==", "CustomPatch.esp"); Size = 21 },
        @{ '$type' = "FromArchive"; To = "Game Folder Files\d3dx9_42.dll"; ArchiveHashPath = @("HTTP_HASH_2==", "d3dx9_42.dll"); Size = 27 },
        @{ '$type' = "PatchedFromArchive"; To = "mods\CustomPatch\PatchedBasis.txt"; ArchiveHashPath = @("GAME_HASH_4=="); PatchID = $octoPatchId; Size = 75 },
        @{ '$type' = "InlineFile"; To = "profiles\Default\modlist.txt"; SourceDataID = $inlineModlistId; Size = 38 },
        @{ '$type' = "InlineFile"; To = "profiles\Default\plugins.txt"; SourceDataID = $inlinePluginsId; Size = 34 },
        @{ '$type' = "RemappedInlineFile"; To = "profiles\Default\SkyrimCustom.ini"; SourceDataID = $remapIniId; Size = 100 }
    )
}
[IO.File]::WriteAllText("$tmpRoot\wj_src\modlist", ($modlistObj | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
$wjFile = "$tmpRoot\StratumTestList.wabbajack"
Compress-Archive -Path "$tmpRoot\wj_src\*" -DestinationPath "$tmpRoot\StratumTestList.zip" -Force
Move-Item "$tmpRoot\StratumTestList.zip" $wjFile -Force

# Also create a 401-trigger .wabbajack for Token-Bug Shield test
$modlist401 = @{
    Name = "TokenShieldTest"
    Author = "QA"
    Version = "1.0"
    GameType = "SkyrimSpecialEdition"
    Archives = @(
        @{ Hash = "H401_1=="; Name = "M1.zip"; Size = 10; State = @{ '$type' = "NexusDownloader, Wabbajack.Lib"; GameName = "SkyrimSpecialEdition"; ModID = 999401; FileID = 1 } },
        @{ Hash = "H401_2=="; Name = "M2.zip"; Size = 10; State = @{ '$type' = "NexusDownloader, Wabbajack.Lib"; GameName = "SkyrimSpecialEdition"; ModID = 999401; FileID = 2 } },
        @{ Hash = "H401_3=="; Name = "M3.zip"; Size = 10; State = @{ '$type' = "NexusDownloader, Wabbajack.Lib"; GameName = "SkyrimSpecialEdition"; ModID = 999401; FileID = 3 } }
    )
    Directives = @()
}
New-Item -ItemType Directory -Path "$tmpRoot\wj401_src" -Force | Out-Null
[IO.File]::WriteAllText("$tmpRoot\wj401_src\modlist", ($modlist401 | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
Compress-Archive -Path "$tmpRoot\wj401_src\*" -DestinationPath "$tmpRoot\Token401.zip" -Force
$wj401File = "$tmpRoot\Token401.wabbajack"
Move-Item "$tmpRoot\Token401.zip" $wj401File -Force

# Start StratumUI --server-only
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
$dl = (Get-Date).AddSeconds(12)
while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
if (!(Test-Path $urlFile)) { try { $uiProc.Kill() } catch {}; throw "StratumUI failed to bind" }
$uri = [Uri]((Get-Content $urlFile -Raw).Trim())
$baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
$hdr = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

$createdProfiles = @(
    (Join-Path $ws 'profiles\wj_stratum_test_wabbajack'),
    (Join-Path $ws 'profiles\wj_stratum_test_wabbajack.stratum'),
    (Join-Path $ws 'profiles\wj_tokenshieldtest'),
    (Join-Path $ws 'profiles\wj_tokenshieldtest.stratum')
)

try {
    # ---------------- T1: Fast .wabbajack Inspection ----------------
    $ins = Invoke-RestMethod "$baseUrl/api/wabbajack/inspect" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        path = $wjFile
    } | ConvertTo-Json)
    Assert-True ($ins.ok -eq $true -and $ins.engineId -eq 'skyrimse' -and $ins.expectedGameVersion -eq '1.6.1170.0' -and $ins.nexusArchives -eq 1 -and $ins.httpArchives -eq 1 -and $ins.cdnArchives -eq 1 -and $ins.gameFileArchives -eq 1 -and $ins.directives.patchedFromArchive -eq 1 -and $ins.directives.remappedInlineFile -eq 1) `
        "T1: .wabbajack inspector parsed Name='$($ins.name)', engine=$($ins.engineId), expectedVer=$($ins.expectedGameVersion), 4 archive sources, 7 directives (Octodiff+Remap+Inline+FromArchive)"

    # ---------------- T2: Full Native Install (Nexus + HTTP + Local Downloads Reuse for CDN + GameFile) ----------------
    New-Item -ItemType Directory -Path "$tmpRoot\user_downloads" -Force | Out-Null
    Copy-Item $cdnZip "$tmpRoot\user_downloads\CustomPatchCDN.zip" -Force
    $st = Invoke-RestMethod "$baseUrl/api/wabbajack/install" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        path = $wjFile
        gameDir = "$tmpRoot\mock_sse"
        downloadsDir = "$tmpRoot\user_downloads"
        customApiHost = "http://127.0.0.1:$mockPort"
    } | ConvertTo-Json)
    $finalP = $null
    for ($k = 0; $k -lt 80; $k++) {
        Start-Sleep -Milliseconds 250
        $finalP = Invoke-RestMethod "$baseUrl/api/wabbajack/progress" -Headers $hdr
        if (-not $finalP.running) { break }
    }
    Assert-True ($finalP.state -eq 'DONE' -and $finalP.archivesDownloaded -eq 2 -and $finalP.archivesReused -eq 2 -and $finalP.directivesApplied -eq 7 -and $finalP.directivesPatched -eq 1 -and $finalP.directivesFailed -eq 0) `
        "T2: Full BYOF Wabbajack install completed cleanly (dl=$($finalP.archivesDownloaded) [Nexus+HTTP], localReused=$($finalP.archivesReused) [LocalDownloads+GameFile], 0 CDN hits, directives=$($finalP.directivesApplied), octodiff=$($finalP.directivesPatched))"

    $profDir = Join-Path $ws 'profiles\wj_stratum_test_wabbajack'
    $stratPath = Join-Path $ws 'profiles\wj_stratum_test_wabbajack.stratum'

    # ---------------- T3: Octodiff ("OCTODELTA") Byte-Exact Output Verification ----------------
    $patchedPath = "$profDir\mods\CustomPatch\PatchedBasis.txt"
    $patchedContent = if (Test-Path $patchedPath) { Get-Content $patchedPath -Raw } else { '' }
    $expectedPatched = "HEADER_ORIGINAL_0123456789|PATCHED_BY_STRATUM_OCTODIFF|TAIL_ORIGINAL_ABCDEF"
    Assert-True ($patchedContent -eq $expectedPatched) `
        "T3: Pure C++20 Octodiff (OCTODELTA) reconstructed exact patched output byte-for-byte!"

    # ---------------- T4: RemappedInlineFile Magic Token Substitution ----------------
    $iniPath = "$profDir\profile\Documents\SkyrimCustom.ini"
    $iniRaw = if (Test-Path $iniPath) { Get-Content $iniPath -Raw } else { '' }
    $fwdGame = "$tmpRoot\mock_sse" -replace '\\', '/'
    Assert-True (($iniRaw -notmatch 'GAME_PATH_MAGIC|MO2_PATH_MAGIC') -and $iniRaw.Contains("GameBack=$tmpRoot\mock_sse") -and $iniRaw.Contains("GameFwd=$fwdGame") -and $iniRaw.Contains("Mo2Back=$profDir")) `
        "T4: RemappedInlineFile resolved all GAME_PATH_MAGIC & MO2_PATH_MAGIC tokens into isolated profile\Documents\SkyrimCustom.ini"

    # ---------------- T5: Exact MO2 Priority Order + Live StratumVFS Execution + Spotless Steam ----------------
    $stratRaw = Get-Content $stratPath -Raw
    $idxCustom = $stratRaw.IndexOf('mods\CustomPatch')
    $idxSkyUi  = $stratRaw.IndexOf('mods\SkyUI_SE')
    $hasGameRoot = $stratRaw.Contains('_WabbajackGameRoot')
    $hasPlugins = Test-Path "$profDir\profile\AppData\plugins.txt"
    $vfsRun = & $runExe --quiet --wait-tree $stratPath $vfsDll "$tmpRoot\mock_sse\SkyrimSE.exe" /c "if exist `"$tmpRoot\mock_sse\Data\SkyUI_SE.esp`" (if exist `"$tmpRoot\mock_sse\Data\PatchedBasis.txt`" (if exist `"$tmpRoot\mock_sse\d3dx9_42.dll`" (exit 0) else (exit 3)) else (exit 2)) else (exit 1)" 2>&1
    $vfsExit = $LASTEXITCODE
    $steamSpotless = -not (Test-Path "$tmpRoot\mock_sse\d3dx9_42.dll") -and -not (Test-Path "$tmpRoot\mock_sse\.stratum_staged_root.txt")
    Assert-True ($idxCustom -gt 0 -and $idxSkyUi -gt $idxCustom -and $hasGameRoot -and $hasPlugins -and $vfsExit -eq 0 -and $steamSpotless) `
        "T5: Exact MO2 modlist.txt order + live StratumVFS served SkyUI + Octodiff patch + staged d3dx9_42.dll (exit=$vfsExit) & left Steam 100% spotless!"

    # ---------------- T6: Wabbajack Token-Bug Shield on 401 ----------------
    $st401 = Invoke-RestMethod "$baseUrl/api/wabbajack/install" -Method Post -Headers $hdr -ContentType 'application/json' -Body (@{
        path = $wj401File
        gameDir = "$tmpRoot\mock_sse"
        customApiHost = "http://127.0.0.1:$mockPort"
    } | ConvertTo-Json)
    $p401 = $null
    for ($k = 0; $k -lt 40; $k++) {
        Start-Sleep -Milliseconds 150
        $p401 = Invoke-RestMethod "$baseUrl/api/wabbajack/progress" -Headers $hdr
        if (-not $p401.running) { break }
    }
    $hits401 = [int](Invoke-RestMethod "http://127.0.0.1:$mockPort/stat401")
    Assert-True ($p401.state -eq 'AUTH_REQUIRED' -and $hits401 -eq 1) `
        "T6: Wabbajack Token-Bug Shield halted IMMEDIATELY on HTTP 401 (state=$($p401.state), Nexus calls=$hits401/3, zero retry spam!)"

    # ---------------- T7: Compliance Check — Zero Third-Party Wabbajack CDN Hosts in StratumUI.exe ----------------
    $binAscii = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($uiExe))
    $noThirdPartyCdn = (-not $binAscii.Contains('authored-files.wabbajack.org')) -and (-not $binAscii.Contains('wabbajack.b-cdn.net')) -and (-not $binAscii.Contains('patches.wabbajack.org'))
    Assert-True $noThirdPartyCdn `
        "T7: StratumUI.exe contains ZERO third-party Wabbajack CDN hostnames (100% clean BYOF compliance!)"
}
finally {
    try { Invoke-RestMethod "http://127.0.0.1:$mockPort/stop" -TimeoutSec 2 | Out-Null } catch {}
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
