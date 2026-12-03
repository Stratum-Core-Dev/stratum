$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = 'D:\StratumWorkspace'
$uiExe   = "$root\build\StratumUI.exe"
$runExe  = "$root\build\StratumRun.exe"
$vfsDll  = "$root\build\StratumVFS_x64.dll"
$urlFile = "$root\ui\server_url.txt"
$sandbox = "$root\tests\trans_sandbox"
$slug    = 'trans_e2e_prof'
$pidTest = "custom-$slug"

$passCount = 0
$failCount = 0
function Assert-Check($id, $cond, $msg) {
    if ($cond) { Write-Host ("[PASS] {0}: {1}" -f $id, $msg) -ForegroundColor Green; $script:passCount++ }
    else       { Write-Host ("[FAIL] {0}: {1}" -f $id, $msg) -ForegroundColor Red;   $script:failCount++ }
}

$nexusKeyFile = "$root\stratum.nexus.json"
$hadRealKey   = Test-Path $nexusKeyFile
$savedRealKey = if ($hadRealKey) { [System.IO.File]::ReadAllText($nexusKeyFile, [System.Text.Encoding]::UTF8) } else { $null }
$idxCacheFile = "$root\cache\nexus_trans_index_fallout4_ru.json"
$hadIdxCache  = Test-Path $idxCacheFile
$savedIdxCache = if ($hadIdxCache) { [System.IO.File]::ReadAllText($idxCacheFile, [System.Text.Encoding]::UTF8) } else { $null }
$baseBinCache = "$root\cache\stratum_base_strings_fallout4_ru.bin"
$hadBaseBin   = Test-Path $baseBinCache
$savedBaseBin = if ($hadBaseBin) { [System.IO.File]::ReadAllBytes($baseBinCache) } else { $null }

function Cleanup-Trans {
    Remove-Item "$root\profiles\$slug.stratum" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\profiles\$slug.stratum.vfs.log" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\profiles\$slug" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_tr_502_*" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_tr_601_*" -Force -ErrorAction SilentlyContinue
    if (Test-Path $sandbox) { Remove-Item $sandbox -Recurse -Force -ErrorAction SilentlyContinue }
    if ($hadRealKey) { [System.IO.File]::WriteAllText($nexusKeyFile, $savedRealKey, (New-Object System.Text.UTF8Encoding($false))) }
    else { Remove-Item $nexusKeyFile -Force -ErrorAction SilentlyContinue }
    if ($hadIdxCache) { [System.IO.File]::WriteAllText($idxCacheFile, $savedIdxCache, (New-Object System.Text.UTF8Encoding($false))) }
    else { Remove-Item $idxCacheFile -Force -ErrorAction SilentlyContinue }
    if ($hadBaseBin) { [System.IO.File]::WriteAllBytes($baseBinCache, $savedBaseBin) }
    else { Remove-Item $baseBinCache -Force -ErrorAction SilentlyContinue }
}

function Write-MinimalTes4Esp($path, [string[]]$masters, [uint32]$numRecords = 10, [uint32]$flags = 0) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $subMs = New-Object System.IO.MemoryStream
    $subBw = New-Object System.IO.BinaryWriter($subMs)
    # HEDR (12 bytes)
    $subBw.Write([System.Text.Encoding]::ASCII.GetBytes('HEDR'))
    $subBw.Write([uint16]12)
    $subBw.Write([single]1.0)
    $subBw.Write([uint32]$numRecords)
    $subBw.Write([uint32]0x800)
    foreach ($m in $masters) {
        $mb = [System.Text.Encoding]::ASCII.GetBytes($m + "`0")
        $subBw.Write([System.Text.Encoding]::ASCII.GetBytes('MAST'))
        $subBw.Write([uint16]$mb.Length)
        $subBw.Write($mb)
        $subBw.Write([System.Text.Encoding]::ASCII.GetBytes('DATA'))
        $subBw.Write([uint16]8)
        $subBw.Write([uint64]0)
    }
    $subBytes = $subMs.ToArray()
    # TES4 24-byte header
    $bw.Write([System.Text.Encoding]::ASCII.GetBytes('TES4'))
    $bw.Write([uint32]$subBytes.Length)
    $bw.Write([uint32]$flags) # flags (0x200 = ESL)
    $bw.Write([uint32]0) # formId
    $bw.Write([uint32]0) # rev
    $bw.Write([uint16]131) # version
    $bw.Write([uint16]0)
    $bw.Write($subBytes)
    [System.IO.File]::WriteAllBytes($path, $ms.ToArray())
}

Cleanup-Trans
Remove-Item $idxCacheFile -Force -ErrorAction SilentlyContinue

Write-Host '=== STRATUM Auto-Localization & Translation Auto-Downloader E2E Suite ===' -ForegroundColor Cyan

# 1. Build fake Fallout 4 Old-Gen (1.10.163) game directory + isolated profile with 3 base mods
$fakeGame = "$sandbox\FakeFO4"
$profDir  = "$root\profiles\$slug"
$mUfo4p   = "$profDir\mods\Unofficial_FO4_Patch"
$mSts     = "$profDir\mods\See_Through_Scopes"
$mAddr    = "$profDir\mods\Address_Library_for_F4SE_Plugins"
$zipsDir  = "$sandbox\cdn_files"
foreach ($d in @(
    "$fakeGame\Data",
    "$mUfo4p\Strings",
    "$mSts\Strings",
    "$mAddr\F4SE\Plugins",
    "$profDir\profile\AppData",
    "$profDir\profile\Documents",
    "$profDir\overwrite\Root",
    "$profDir\overwrite\Data",
    "$profDir\overwrite\ForkData",
    "$profDir\user_fork",
    "$sandbox\tr_og\Data\Strings",
    "$sandbox\tr_ng\Data\Strings",
    "$sandbox\tr_sts\Data\Strings",
    "$sandbox\tr_sts\Data\F4SE\Plugins",
    $zipsDir
)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }

'stub' | Set-Content "$fakeGame\Fallout4.exe"
'oldgen_f4se' | Set-Content "$fakeGame\f4se_1_10_163.dll"

'ENGLISH_BASE_TEXT_V1' | Set-Content -NoNewline "$mUfo4p\Strings\UFO4P_en.STRINGS"
Write-MinimalTes4Esp "$mUfo4p\Unofficial Fallout 4 Patch.esp" @('Fallout4.esm') 500 0
'{"domainName":"fallout4","modId":4598,"fileId":111,"modName":"Unofficial Fallout 4 Patch","version":"2.1.5"}' | Set-Content -Encoding UTF8 "$mUfo4p\.stratum_meta.json"

'ENGLISH_STS_V1' | Set-Content -NoNewline "$mSts\Strings\STS_en.STRINGS"
Write-MinimalTes4Esp "$mSts\SeeThroughScopes.esp" @('Fallout4.esm') 120 0x200
# Deliberately no .stratum_meta.json on See_Through_Scopes to test Tier B normalized title matching!

'addrlib' | Set-Content -NoNewline "$mAddr\F4SE\Plugins\version-1-10-163-0.bin"
'{"domainName":"fallout4","modId":47327,"fileId":222,"modName":"Address Library for F4SE Plugins","version":"1.10.163"}' | Set-Content -Encoding UTF8 "$mAddr\.stratum_meta.json"

"*Unofficial Fallout 4 Patch.esp`r`n*SeeThroughScopes.esp`r`n" | Set-Content -NoNewline "$profDir\profile\AppData\plugins.txt"

$stratumContent = @"
# STRATUM Multi-Engine Profile (Auto-Localization E2E)
# engine=fallout4

[root]
virtual=$fakeGame
overwrite=$profDir\overwrite\Root
isolate=0

[root]
virtual=$fakeGame\Data
overwrite=$profDir\overwrite\Data
fork_overwrite=$profDir\overwrite\ForkData
isolate=0
layer=$mUfo4p
layer=$mSts
layer=$mAddr
"@
[System.IO.File]::WriteAllText("$root\profiles\$slug.stratum", $stratumContent, (New-Object System.Text.UTF8Encoding($false)))

# Build translation archives: OG vs NG for UFO4P (with outdated 100-record ESP), and STS with broken-master ESP + un-ESLified ESP + native DLL!
'RUSSIAN_TRANSLATION_OG_V215' | Set-Content -NoNewline "$sandbox\tr_og\Data\Strings\UFO4P_en.STRINGS"
Write-MinimalTes4Esp "$sandbox\tr_og\Data\Unofficial Fallout 4 Patch.esp" @('Fallout4.esm') 100 0
'RUSSIAN_TRANSLATION_NG_WRONG' | Set-Content -NoNewline "$sandbox\tr_ng\Data\Strings\UFO4P_en.STRINGS"
'RUSSIAN_STS_OK' | Set-Content -NoNewline "$sandbox\tr_sts\Data\Strings\STS_en.STRINGS"
Write-MinimalTes4Esp "$sandbox\tr_sts\Data\BrokenOutdatedTrans.esp" @('NonExistentMaster999.esm') 20 0
Write-MinimalTes4Esp "$sandbox\tr_sts\Data\SeeThroughScopes.esp" @('Fallout4.esm') 120 0
'fake_dll' | Set-Content -NoNewline "$sandbox\tr_sts\Data\F4SE\Plugins\bad_trans.dll"

Compress-Archive -Path "$sandbox\tr_og\*"  -DestinationPath "$zipsDir\ufo4p_ru_og.zip" -Force
Compress-Archive -Path "$sandbox\tr_ng\*"  -DestinationPath "$zipsDir\ufo4p_ru_ng.zip" -Force
Compress-Archive -Path "$sandbox\tr_sts\*" -DestinationPath "$zipsDir\sts_ru_esp.zip"  -Force

# 2. Local Mock Nexus Server (GraphQL translation index + v1 files.json + CDN + 401 shield)
$mockScript   = "$sandbox\mock_trans_nexus.ps1"
$mockPortFile = "$sandbox\mock_port.txt"
$mockLogFile  = "$sandbox\mock_calls.log"
@"
`$ErrorActionPreference = 'Stop'
`$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
`$listener.Start()
`$port = (`$listener.LocalEndpoint).Port
Set-Content -Path '$mockPortFile' -Value `$port
`$zOg  = [System.IO.File]::ReadAllBytes('$zipsDir\ufo4p_ru_og.zip')
`$zNg  = [System.IO.File]::ReadAllBytes('$zipsDir\ufo4p_ru_ng.zip')
`$zSts = [System.IO.File]::ReadAllBytes('$zipsDir\sts_ru_esp.zip')
`$deadline = (Get-Date).AddSeconds(45)
while ((Get-Date) -lt `$deadline) {
    if (!`$listener.Pending()) { Start-Sleep -Milliseconds 25; continue }
    `$client = `$listener.AcceptTcpClient()
    try {
        `$ns = `$client.GetStream()
        `$buf = New-Object byte[] 16384
        `$n = `$ns.Read(`$buf, 0, `$buf.Length)
        if (`$n -le 0) { `$client.Close(); continue }
        `$req = [System.Text.Encoding]::UTF8.GetString(`$buf, 0, `$n)
        `$first = (`$req -split "`r`n")[0]
        `$parts = `$first -split ' '
        `$path = `$parts[1]
        Add-Content -Path '$mockLogFile' -Value `$path
        `$hasValidKey = (`$req -match 'apikey:\s*TEST_TRANS_PREMIUM_KEY')
        `$code = '200 OK'; `$ct = 'application/json'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{}')

        if (`$path -eq '/v2/graphql') {
            if (`$req -match 'GetTagTrans') {
                `$gql = '{"data":{"mods":{"totalCount":1,"nodes":[{"modId":90002,"name":"See Through Scopes - Russian (RU)","version":"2.5","downloads":12500,"endorsements":420,"modRequirements":{"nexusRequirements":{"nodes":[]}}}]}}}'
            } else {
                `$gql = '{"data":{"mods":{"totalCount":4,"nodes":[{"modId":90001,"name":"Unofficial Fallout 4 Patch - Russian Translation","version":"2.1.5","downloads":45000,"endorsements":1800,"languageName":"Russian","modRequirements":{"nexusRequirements":{"nodes":[{"modId":"4598","modName":"Unofficial Fallout 4 Patch"},{"modId":"47327","modName":"Address Library"}]}}},{"modId":90002,"name":"See Through Scopes - Russian (RU)","version":"2.5","downloads":12500,"endorsements":420,"languageName":"Russian","modRequirements":{"nexusRequirements":{"nodes":[]}}},{"modId":90003,"name":"See Through Scopes","version":"9.9","downloads":99999,"endorsements":500,"languageName":"English","modRequirements":{"nexusRequirements":{"nodes":[]}}},{"modId":90004,"name":"Uninstalled Quest Mod Russian Translation","version":"1.0","downloads":3000,"endorsements":50,"languageName":"Russian","modRequirements":{"nexusRequirements":{"nodes":[{"modId":"999999","modName":"Missing Quest"}]}}}]}}}'
            }
            `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes(`$gql)
        } elseif (`$path -eq '/v1/games/fallout4/mods/90001/files.json') {
            if (!`$hasValidKey) { `$code = '401 Unauthorized'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Invalid API key"}') }
            else {
                `$fj = '{"files":[{"file_id":501,"name":"UFO4P RU Next-Gen AE 1.10.984","file_name":"ufo4p_ru_ng.zip","version":"2.1.6","category_name":"MAIN","is_primary":true,"uploaded_timestamp":1710000000},{"file_id":502,"name":"UFO4P RU Old-Gen OG 1.10.163","file_name":"ufo4p_ru_og.zip","version":"2.1.5","category_name":"MAIN","is_primary":false,"uploaded_timestamp":1700000000}]}'
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes(`$fj)
            }
        } elseif (`$path -eq '/v1/games/fallout4/mods/90002/files.json') {
            if (!`$hasValidKey) { `$code = '401 Unauthorized'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Invalid API key"}') }
            else {
                `$fj = '{"files":[{"file_id":601,"name":"See Through Scopes RU","file_name":"sts_ru_esp.zip","version":"2.5","category_name":"MAIN","is_primary":true,"uploaded_timestamp":1705000000}]}'
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes(`$fj)
            }
        } elseif (`$path -match '/mods/90001/files/502/download_link\.json') {
            if (!`$hasValidKey) { `$code = '401 Unauthorized'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Invalid API key"}') }
            else { `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('[{"name":"LocalCDN","URI":"http://127.0.0.1:' + `$port + '/cdn/ufo4p_ru_og.zip"}]') }
        } elseif (`$path -match '/mods/90001/files/501/download_link\.json') {
            `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('[{"name":"LocalCDN","URI":"http://127.0.0.1:' + `$port + '/cdn/ufo4p_ru_ng.zip"}]')
        } elseif (`$path -match '/mods/90002/files/601/download_link\.json') {
            if (!`$hasValidKey) { `$code = '401 Unauthorized'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Invalid API key"}') }
            else { `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('[{"name":"LocalCDN","URI":"http://127.0.0.1:' + `$port + '/cdn/sts_ru_esp.zip"}]') }
        } elseif (`$path -eq '/cdn/ufo4p_ru_og.zip')  { `$ct = 'application/octet-stream'; `$bodyBytes = `$zOg
        } elseif (`$path -eq '/cdn/ufo4p_ru_ng.zip')  { `$ct = 'application/octet-stream'; `$bodyBytes = `$zNg
        } elseif (`$path -eq '/cdn/sts_ru_esp.zip')   { `$ct = 'application/octet-stream'; `$bodyBytes = `$zSts
        } else { `$code = '404 Not Found' }

        `$hdr = "HTTP/1.1 `$code`r`nContent-Type: `$ct`r`nContent-Length: `$(`$bodyBytes.Length)`r`nConnection: close`r`n`r`n"
        `$hb = [System.Text.Encoding]::ASCII.GetBytes(`$hdr)
        `$ns.Write(`$hb, 0, `$hb.Length)
        `$ns.Write(`$bodyBytes, 0, `$bodyBytes.Length)
        `$ns.Flush()
    } finally { `$client.Close() }
}
`$listener.Stop()
"@ | Set-Content -Encoding UTF8 $mockScript

# Write test Nexus key temporarily
[System.IO.File]::WriteAllText($nexusKeyFile, '{"apiKey":"TEST_TRANS_PREMIUM_KEY"}', (New-Object System.Text.UTF8Encoding($false)))

$mockProc = Start-Process -FilePath 'powershell.exe' -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $mockScript) -PassThru -WindowStyle Hidden
if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden

try {
    $dl = (Get-Date).AddSeconds(12)
    while ((!(Test-Path $urlFile) -or !(Test-Path $mockPortFile)) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile) -or !(Test-Path $mockPortFile)) { throw "Servers failed to start" }
    $mockPort = (Get-Content $mockPortFile -Raw).Trim()
    $mockHost = "http://127.0.0.1:$mockPort"

    $uri = [Uri]((Get-Content $urlFile -Raw).Trim())
    $baseUrl = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }
    function Api-Get($p) { return Invoke-RestMethod -Uri "$baseUrl$p" -Headers $hdrs -Method Get }
    function Api-Post($p, $obj) {
        $json = $obj | ConvertTo-Json -Depth 8
        return Invoke-RestMethod -Uri "$baseUrl$p" -Headers $hdrs -Method Post -ContentType 'application/json; charset=utf-8' -Body ([System.Text.Encoding]::UTF8.GetBytes($json))
    }

    # T1: 8-Locale parity check (446 keys including trans.*)
    $locDir = "$root\ui\web\locales"
    $enObj = ([System.IO.File]::ReadAllText("$locDir\en.json", [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
    $enKeys = @($enObj.PSObject.Properties.Name | Sort-Object)
    $parity = $true
    foreach ($lf in (Get-ChildItem "$locDir\*.json")) {
        $o = ([System.IO.File]::ReadAllText($lf.FullName, [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
        if (((@($o.PSObject.Properties.Name | Sort-Object)) -join '|') -ne ($enKeys -join '|')) { $parity = $false }
    }
    Assert-Check 'T1' ($parity -and ($enKeys -contains 'nav.translations') -and ($enKeys -contains 'trans.btn.scan') -and ($enKeys -contains 'trans.btn.clear')) ("All 8 locales 100% key parity ($($enKeys.Count) keys each) with Auto-Localization keys")

    # T2: Scan matches exact mod_id (UFO4P) + title_match (See Through Scopes) with ZERO false positives on Address Library or non-translations
    $scan1 = Api-Post '/api/translations/scan' @{ profileId = $pidTest; language = 'ru'; bypassCache = $true; customApiHost = $mockHost }
    $cUfo = $scan1.candidates | Where-Object { $_.transModId -eq 90001 }
    $cSts = $scan1.candidates | Where-Object { $_.transModId -eq 90002 }
    $cBad = $scan1.candidates | Where-Object { $_.transModId -eq 90003 -or $_.transModId -eq 90004 -or $_.sourceModId -eq 47327 }
    Assert-Check 'T2' ($scan1.ok -and $scan1.fromCache -eq $false -and $scan1.matchedCount -eq 2 -and $cUfo.matchType -eq 'mod_id' -and $cSts.matchType -eq 'title_match' -and ($null -eq $cBad -or @($cBad).Count -eq 0)) ("GraphQL scan matched exact mod_id (UFO4P) + title_match (See Through Scopes), rejected frameworks & false positives")

    # T3: 24h local translation index cache hit (0 extra GraphQL quota burned!)
    $callsBefore = (Get-Content $mockLogFile | Measure-Object).Count
    $scan2 = Api-Post '/api/translations/scan' @{ profileId = $pidTest; language = 'ru'; bypassCache = $false; customApiHost = $mockHost }
    $callsAfter = (Get-Content $mockLogFile | Measure-Object).Count
    Assert-Check 'T3' ($scan2.ok -and $scan2.fromCache -eq $true -and $scan2.matchedCount -eq 2 -and $callsAfter -eq $callsBefore) ("24h local index cache hit: 0 extra Nexus GraphQL calls burned!")

    # T4: 1-Click Auto-Download & Mount preferring Old-Gen (1.10.163) file 502 over Next-Gen 501 + safe top VFS layer!
    $items = @($scan1.candidates | ForEach-Object {
        @{ transModId = $_.transModId; transModName = $_.transModName; domainName = $_.domainName; sourceModName = $_.sourceModName; sourceVersion = $_.sourceVersion; sourceModId = $_.sourceModId }
    })
    $instStart = Api-Post '/api/translations/install' @{ profileId = $pidTest; language = 'ru'; items = $items; customApiHost = $mockHost }
    $job = $null
    $jdl = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $jdl) {
        $job = Api-Get '/api/translations/job'
        if (-not $job.running -and $job.state -ne 'DOWNLOADING' -and $job.state -ne 'EXTRACTING' -and $job.state -ne 'MOUNTING') { break }
        Start-Sleep -Milliseconds 150
    }
    $stratumAfter = [System.IO.File]::ReadAllText("$root\profiles\$slug.stratum", [System.Text.Encoding]::UTF8)
    $ogFileFound = @(Get-ChildItem "$profDir\mods_translations\ru" -Recurse -File -Filter 'UFO4P_en.STRINGS')
    $ogContent = if ($ogFileFound.Count -gt 0) { [System.IO.File]::ReadAllText($ogFileFound[0].FullName, [System.Text.Encoding]::UTF8) } else { '' }
    Assert-Check 'T4' ($instStart.ok -and $job.state -eq 'DONE' -and $job.installedMods -eq 2 -and $ogContent -eq 'RUSSIAN_TRANSLATION_OG_V215' -and ($stratumAfter -match 'mods_translations\\ru\\')) ("Auto-downloaded 2 translations, picked Old-Gen (1.10.163) file over NG, mounted top VFS layer!")

    # T5: Binary TES4 4-Layer Safety Shield (Missing Master + HEDR Version Skew + ESL Flag Mismatch + Native DLL Block)!
    $qMast = @(Get-ChildItem "$profDir\mods_translations\ru" -Recurse -File -Filter 'BrokenOutdatedTrans.esp.stratum_disabled')
    $qSkew = @(Get-ChildItem "$profDir\mods_translations\ru" -Recurse -File -Filter 'Unofficial Fallout 4 Patch.esp.stratum_disabled')
    $qEsl  = @(Get-ChildItem "$profDir\mods_translations\ru" -Recurse -File -Filter 'SeeThroughScopes.esp.stratum_disabled')
    $qDll  = @(Get-ChildItem "$profDir\mods_translations\ru" -Recurse -File -Filter 'bad_trans.dll.stratum_disabled')
    $warnText = ($job.warnings -join ' | ')
    Assert-Check 'T5' ($qMast.Count -eq 1 -and $qSkew.Count -eq 1 -and $qEsl.Count -eq 1 -and $qDll.Count -eq 1 -and ($warnText -match 'NonExistentMaster999\.esm') -and ($warnText -match 'outdated version: 100 vs 500') -and ($warnText -match 'ESL/ESM flag mismatch') -and ($warnText -match 'native DLL blocked')) ("4-Layer Safety Shield quarantined missing master, outdated HEDR (100 vs 500), un-ESLified ESP & native DLL!")

    # T6: LIVE Kernel VFS (StratumRun + StratumVFS_x64.dll) sees Russian strings while base English files stay 100% untouched!
    $vfsProbeOut = "$sandbox\vfs_probe_ru.txt"
    $batRu = "$sandbox\probe_ru.cmd"
    "@echo off`ntype `"$fakeGame\Data\Strings\UFO4P_en.STRINGS`" > `"$vfsProbeOut`"`necho. >> `"$vfsProbeOut`"`ntype `"$fakeGame\Data\Strings\STS_en.STRINGS`" >> `"$vfsProbeOut`"`n" | Set-Content -Encoding ASCII $batRu
    $pVfs = Start-Process -FilePath $runExe -ArgumentList @('--quiet', "$root\profiles\$slug.stratum", $vfsDll, "$env:SystemRoot\System32\cmd.exe", '/c', $batRu) -Wait -PassThru -NoNewWindow
    $vfsSeen = if (Test-Path $vfsProbeOut) { (Get-Content $vfsProbeOut -Raw).Trim() -replace '\r?\n', ' :: ' } else { '' }
    $baseDisk = [System.IO.File]::ReadAllText("$mUfo4p\Strings\UFO4P_en.STRINGS", [System.Text.Encoding]::UTF8)
    Assert-Check 'T6' ($pVfs.ExitCode -eq 0 -and ($vfsSeen -match 'RUSSIAN_TRANSLATION_OG_V215') -and ($vfsSeen -match 'RUSSIAN_STS_OK') -and ($baseDisk -eq 'ENGLISH_BASE_TEXT_V1')) ("LIVE StratumVFS serves Russian overlay ($vfsSeen) while base English mod stays 100% untouched!")

    # T7: Wabbajack Token-Bug Shield (401 immediately halts translation job with AUTH_REQUIRED!)
    [System.IO.File]::WriteAllText($nexusKeyFile, '{"apiKey":"EXPIRED_BAD_KEY_401"}', (New-Object System.Text.UTF8Encoding($false)))
    Api-Post '/api/translations/install' @{ profileId = $pidTest; language = 'ru'; items = @($items[0]); customApiHost = $mockHost } | Out-Null
    $job401 = $null
    $jdl2 = (Get-Date).AddSeconds(10)
    while ((Get-Date) -lt $jdl2) {
        $job401 = Api-Get '/api/translations/job'
        if (-not $job401.running) { break }
        Start-Sleep -Milliseconds 120
    }
    Assert-Check 'T7' ($job401.state -eq 'AUTH_REQUIRED') ("Wabbajack Token-Bug Shield halted immediately on 401 -> state=AUTH_REQUIRED!")

    # T7b (Auto String-Forwarder): Forward Russian strings from localized Fallout4.esm + Fallout4_ru.STRINGS over English ComplexSorter.esp preserving [Resource] FallUI tag!
    $strDir = "$fakeGame\Data\Strings"
    New-Item -ItemType Directory -Force -Path $strDir | Out-Null
    # Build minimal Fallout4_ru.STRINGS (id=1 -> UTF-8 Russian "Кислота")
    $ruAcidBytes = [byte[]](0xD0,0x9A,0xD0,0xB8,0xD1,0x81,0xD0,0xBB,0xD0,0xBE,0xD1,0x82,0xD0,0xB0,0x00)
    $stMs = New-Object System.IO.MemoryStream; $stBw = New-Object System.IO.BinaryWriter($stMs)
    $stBw.Write([uint32]1); $stBw.Write([uint32]$ruAcidBytes.Length)
    $stBw.Write([uint32]1); $stBw.Write([uint32]0)
    $stBw.Write($ruAcidBytes)
    [System.IO.File]::WriteAllBytes("$strDir\Fallout4_ru.STRINGS", $stMs.ToArray())

    # Helper: build TES4 plugin with 1 GRUP(MISC) containing 1 MISC record (FormID 0x00001234)
    function Write-MiscPlugin($outPath, [bool]$isLocalized, [string[]]$masters, [byte[]]$fullBytes) {
        $ms = New-Object System.IO.MemoryStream; $bw = New-Object System.IO.BinaryWriter($ms)
        $hSub = New-Object System.IO.MemoryStream; $hBw = New-Object System.IO.BinaryWriter($hSub)
        $hBw.Write([Text.Encoding]::ASCII.GetBytes('HEDR')); $hBw.Write([uint16]12); $hBw.Write([single]1.0); $hBw.Write([uint32]1); $hBw.Write([uint32]0x800)
        foreach ($m in $masters) {
            $mb = [Text.Encoding]::ASCII.GetBytes($m + "`0")
            $hBw.Write([Text.Encoding]::ASCII.GetBytes('MAST')); $hBw.Write([uint16]$mb.Length); $hBw.Write($mb)
            $hBw.Write([Text.Encoding]::ASCII.GetBytes('DATA')); $hBw.Write([uint16]8); $hBw.Write([uint64]0)
        }
        $hb = $hSub.ToArray()
        $bw.Write([Text.Encoding]::ASCII.GetBytes('TES4')); $bw.Write([uint32]$hb.Length)
        $bw.Write([uint32]$(if ($isLocalized) { 0x81 } else { 0x200 })) # Localized ESM or ESL ESP
        $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint16]131); $bw.Write([uint16]0)
        $bw.Write($hb)

        # MISC record (FULL subrecord)
        $rSub = New-Object System.IO.MemoryStream; $rBw = New-Object System.IO.BinaryWriter($rSub)
        $rBw.Write([Text.Encoding]::ASCII.GetBytes('FULL')); $rBw.Write([uint16]$fullBytes.Length); $rBw.Write($fullBytes)
        $rb = $rSub.ToArray()
        $grupSz = [uint32](24 + 24 + $rb.Length)
        $bw.Write([Text.Encoding]::ASCII.GetBytes('GRUP')); $bw.Write($grupSz); $bw.Write([Text.Encoding]::ASCII.GetBytes('MISC'))
        $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([Text.Encoding]::ASCII.GetBytes('MISC')); $bw.Write([uint32]$rb.Length); $bw.Write([uint32]0)
        $bw.Write([uint32]0x00001234); $bw.Write([uint32]0); $bw.Write([uint16]131); $bw.Write([uint16]0)
        $bw.Write($rb)
        [System.IO.File]::WriteAllBytes($outPath, $ms.ToArray())
    }
    # Localized Russian Fallout4.esm (FULL = uint32 stringId=1)
    Write-MiscPlugin "$fakeGame\Data\Fallout4.esm" $true @() ([BitConverter]::GetBytes([uint32]1))
    # English ComplexSorter.esp inside base mod (FULL = "[Resource] Acid\0")
    $enSorterFull = [Text.Encoding]::ASCII.GetBytes("[Resource] Acid`0")
    Write-MiscPlugin "$mUfo4p\ComplexSorter.esp" $false @('Fallout4.esm') $enSorterFull
    Add-Content -Path "$profDir\profile\AppData\plugins.txt" -Value '*ComplexSorter.esp'

    $fwd = Api-Post '/api/translations/forward-strings' @{ profileId = $pidTest; language = 'ru' }
    $fwdEsp = "$profDir\mods_translations\ru\_StratumStringForwarder\ComplexSorter.esp"
    $fwdOk = $false
    if (Test-Path $fwdEsp) {
        $fb = [System.IO.File]::ReadAllBytes($fwdEsp)
        $tLen = 24 + [BitConverter]::ToUInt32($fb, 4)
        $gSz  = [BitConverter]::ToUInt32($fb, $tLen + 4)
        $exactGrupMath = ($tLen + $gSz -eq $fb.Length)
        $expectedFull = [Text.Encoding]::UTF8.GetBytes('[Resource] ') + $ruAcidBytes[0..($ruAcidBytes.Length-2)]
        $fbUtf8 = [Text.Encoding]::UTF8.GetString($fb)
        $expStr = [Text.Encoding]::UTF8.GetString($expectedFull)
        $baseStillEn = ([Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes("$mUfo4p\ComplexSorter.esp"))).Contains('[Resource] Acid')
        $fwdOk = ($exactGrupMath -and $fbUtf8.Contains($expStr) -and $baseStillEn)
    }
    Assert-Check 'T8' ($fwd.ok -and $fwd.pluginsPatched -ge 1 -and $fwd.stringsForwarded -ge 1 -and $fwd.sorterTagsPreserved -ge 1 -and $fwdOk) ("TES4 Auto String-Forwarder localized ComplexSorter.esp ([Resource] Acid -> [Resource] RU), exact GRUP size & base untouched!")

    # T9: 1-Click Rollback removes mods_translations (including _StratumStringForwarder) cleanly and live VFS reverts to English!
    $clr = Api-Post '/api/translations/clear' @{ profileId = $pidTest }
    $vfsProbeEn = "$sandbox\vfs_probe_en.txt"
    $batEn = "$sandbox\probe_en.cmd"
    "@echo off`ntype `"$fakeGame\Data\Strings\UFO4P_en.STRINGS`" > `"$vfsProbeEn`"`n" | Set-Content -Encoding ASCII $batEn
    Start-Process -FilePath $runExe -ArgumentList @('--quiet', "$root\profiles\$slug.stratum", $vfsDll, "$env:SystemRoot\System32\cmd.exe", '/c', $batEn) -Wait -PassThru -NoNewWindow | Out-Null
    $enSeen = if (Test-Path $vfsProbeEn) { (Get-Content $vfsProbeEn -Raw).Trim() } else { '' }
    Assert-Check 'T9' ($clr.ok -and $clr.removedCount -ge 3 -and !(Test-Path "$profDir\mods_translations") -and $enSeen -eq 'ENGLISH_BASE_TEXT_V1') ("1-click rollback removed all translation + StringForwarder layers & VFS cleanly reverted to base English!")

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($mockProc -and !$mockProc.HasExited) { Stop-Process -Id $mockProc.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 300
    Cleanup-Trans
}

Write-Host ("`nSUMMARY: {0} PASS, {1} FAIL" -f $passCount, $failCount) -ForegroundColor $(if ($failCount -eq 0) { 'Green' } else { 'Red' })
if ($failCount -ne 0) { exit 1 }
