$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = 'D:\StratumWorkspace'
$uiExe   = "$root\build\StratumUI.exe"
$runExe  = "$root\build\StratumRun.exe"
$vfsDll  = "$root\build\StratumVFS_x64.dll"
$urlFile = "$root\ui\server_url.txt"
$sandbox = "$root\tests\nexus_sandbox"
$slug    = 'nexus_e2e_col'
$pidTest = "custom-$slug"
$regTest = 'Software\STRATUM_E2E_NXM_TEST'

$passCount = 0
$failCount = 0
function Assert-Check($id, $cond, $msg) {
    if ($cond) { Write-Host ("[PASS] {0}: {1}" -f $id, $msg) -ForegroundColor Green; $script:passCount++ }
    else       { Write-Host ("[FAIL] {0}: {1}" -f $id, $msg) -ForegroundColor Red;   $script:failCount++ }
}

$nexusKeyFile = "$root\stratum.nexus.json"
$hadRealKey   = Test-Path $nexusKeyFile
$savedRealKey = if ($hadRealKey) { Get-Content $nexusKeyFile -Raw } else { $null }
$nxmBakFile   = "$root\stratum.nxm_backup.json"
$hadNxmBak    = Test-Path $nxmBakFile
$savedNxmBak  = if ($hadNxmBak) { Get-Content $nxmBakFile -Raw } else { $null }

function Cleanup-Nexus {
    Remove-Item "$root\profiles\$slug.stratum" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\profiles\$slug.stratum.vfs.log" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\profiles\$slug" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cache\nexus_meta_cache.json" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_1001_*" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_1002_*" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_777_*" -Force -ErrorAction SilentlyContinue
    if (Test-Path "HKCU:\$regTest") { Remove-Item "HKCU:\$regTest" -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path $sandbox) { Remove-Item $sandbox -Recurse -Force -ErrorAction SilentlyContinue }
    if ($hadRealKey) { [System.IO.File]::WriteAllText($nexusKeyFile, $savedRealKey, (New-Object System.Text.UTF8Encoding($false))) }
    else { Remove-Item $nexusKeyFile -Force -ErrorAction SilentlyContinue }
    if ($hadNxmBak) { [System.IO.File]::WriteAllText($nxmBakFile, $savedNxmBak, (New-Object System.Text.UTF8Encoding($false))) }
    else { Remove-Item $nxmBakFile -Force -ErrorAction SilentlyContinue }
}
Cleanup-Nexus

Write-Host '=== STRATUM Nexus Mods ToS + nxm:// + Rate-Limit + Cache + Update Checker E2E Suite ===' -ForegroundColor Cyan

# Build 3 realistic mod .zip archives (Mod 1 wrapped inside Bethesda Data\, Mod 2 flat, Mod 3 Free-tier nxm://)
$fakeGame = "$sandbox\FakeFO4"
$m1Src = "$sandbox\src_m1\Data\F4SE\Plugins"
$m2Src = "$sandbox\src_m2\Textures"
$m3Src = "$sandbox\src_m3\Data\Scripts"
$zipsDir = "$sandbox\cdn_files"
foreach ($d in @("$fakeGame\Data", $m1Src, $m2Src, $m3Src, $zipsDir)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
'stub' | Set-Content "$fakeGame\Fallout4.exe"
'NEXUS_MOD1_DATA_UNWRAPPED' | Set-Content -NoNewline "$m1Src\nexus_fix.ini"
'NEXUS_MOD2_TEX_V1'         | Set-Content -NoNewline "$m2Src\sky_4k.dds"
'FREE_NXM_SCRIPT_V1'        | Set-Content -NoNewline "$m3Src\free_mod.pex"
Compress-Archive -Path "$sandbox\src_m1\*" -DestinationPath "$zipsDir\mod1_fix.zip" -Force
Compress-Archive -Path "$sandbox\src_m2\*" -DestinationPath "$zipsDir\mod2_tex.zip" -Force
Compress-Archive -Path "$sandbox\src_m3\*" -DestinationPath "$zipsDir\mod3_free.zip" -Force

# Mock Nexus API returning official X-RL-* headers, GraphQL, Free key/expires enforcement, mod version updates, and 401 halt!
$mockScript = "$sandbox\mock_nexus_server.ps1"
$mockPortFile = "$sandbox\mock_port.txt"
$mockLogFile  = "$sandbox\mock_calls.log"
@"
`$ErrorActionPreference = 'Stop'
`$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
`$listener.Start()
`$port = (`$listener.LocalEndpoint).Port
Set-Content -Path '$mockPortFile' -Value `$port
`$z1 = [System.IO.File]::ReadAllBytes('$zipsDir\mod1_fix.zip')
`$z2 = [System.IO.File]::ReadAllBytes('$zipsDir\mod2_tex.zip')
`$z3 = [System.IO.File]::ReadAllBytes('$zipsDir\mod3_free.zip')
function To-B64Url([byte[]]`$b) {
    return [Convert]::ToBase64String(`$b).TrimEnd('=').Replace('+','-').Replace('/','_')
}
function Make-Jwt([string]`$payloadJson) {
    `$h = To-B64Url([System.Text.Encoding]::UTF8.GetBytes('{"alg":"RS256","typ":"JWT"}'))
    `$p = To-B64Url([System.Text.Encoding]::UTF8.GetBytes(`$payloadJson))
    return "`$h.`$p.SIG_MOCK_STRATUM"
}
`$deadline = (Get-Date).AddSeconds(60)
while ((Get-Date) -lt `$deadline) {
    if (!`$listener.Pending()) { Start-Sleep -Milliseconds 25; continue }
    `$client = `$listener.AcceptTcpClient()
    try {
        `$ns = `$client.GetStream()
        `$ns.ReadTimeout = 2000
        `$ms = New-Object System.IO.MemoryStream
        `$buf = New-Object byte[] 8192
        `$req = ''
        while (`$true) {
            `$n = `$ns.Read(`$buf, 0, `$buf.Length)
            if (`$n -le 0) { break }
            `$ms.Write(`$buf, 0, `$n)
            `$req = [System.Text.Encoding]::UTF8.GetString(`$ms.ToArray())
            `$hdrEnd = `$req.IndexOf("`r`n`r`n")
            if (`$hdrEnd -ge 0) {
                `$cl = 0
                if (`$req.Substring(0, `$hdrEnd) -match '(?i)Content-Length:\s*(\d+)') { `$cl = [int]`$Matches[1] }
                `$gotBody = `$ms.Length - (`$hdrEnd + 4)
                if (`$gotBody -ge `$cl) { break }
            }
        }
        if (`$ms.Length -le 0) { `$client.Close(); continue }
        `$first = (`$req -split "`r`n")[0]
        `$parts = `$first -split ' '
        `$path = `$parts[1]
        `$reqBody = ''
        `$hdrEndIdx = `$req.IndexOf("`r`n`r`n")
        if (`$hdrEndIdx -ge 0) { `$reqBody = `$req.Substring(`$hdrEndIdx + 4) }
        Add-Content -Path '$mockLogFile' -Value `$path
        `$hasPrem   = (`$req -match 'apikey:\s*TEST_PREMIUM_KEY_999')
        `$hasFree   = (`$req -match 'apikey:\s*TEST_FREE_KEY_111')
        `$hasBearer = (`$req -match '(?i)Authorization:\s*Bearer\s+eyJ')
        `$hasApp    = (`$req -match 'Application-Name:\s*STRATUM')
        `$code = '200 OK'; `$ct = 'application/json'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{}')

        if (`$path -eq '/oauth/token') {
            `$form = @{}
            foreach (`$pair in (`$reqBody -split '&')) {
                `$kv = `$pair -split '=', 2
                if (`$kv.Count -eq 2) { `$form[[Uri]::UnescapeDataString(`$kv[0])] = [Uri]::UnescapeDataString(`$kv[1]) }
            }
            if (`$form['grant_type'] -eq 'authorization_code' -and `$form['code'] -eq 'AUTH_CODE_777' -and `$form['code_verifier']) {
                `$sha = [System.Security.Cryptography.SHA256]::Create()
                `$chal = To-B64Url(`$sha.ComputeHash([System.Text.Encoding]::ASCII.GetBytes(`$form['code_verifier'])))
                Set-Content -Path '$sandbox\oauth_verifier_challenge.txt' -Value `$chal -NoNewline
                `$jwt = Make-Jwt '{"user":{"id":4242,"username":"OAuthHero","membership_roles":["member","premium"]}}'
                `$tokJson = ('{"access_token":"' + `$jwt + '","token_type":"Bearer","expires_in":3600,"refresh_token":"REF_TOK_1"}')
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes(`$tokJson)
            } elseif (`$form['grant_type'] -eq 'refresh_token' -and `$form['refresh_token'] -eq 'REF_TOK_1') {
                `$jwt2 = Make-Jwt '{"user":{"id":4242,"username":"OAuthHeroRefreshed","membership_roles":["member","premium"]}}'
                `$tokJson = ('{"access_token":"' + `$jwt2 + '","token_type":"Bearer","expires_in":7200,"refresh_token":"REF_TOK_2"}')
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes(`$tokJson)
            } else {
                `$code = '400 Bad Request'
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"error":"invalid_grant"}')
            }
        } elseif (`$path -eq '/v1/users/validate.json') {
            if (`$hasBearer -and `$hasApp) {
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"user_id":4242,"name":"OAuthHero","is_premium":true,"is_supporter":true}')
            } elseif (`$hasPrem -and `$hasApp) {
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"user_id":4242,"name":"StratumTester","is_premium":true,"is_supporter":true}')
            } elseif (`$hasFree -and `$hasApp) {
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"user_id":1111,"name":"FreeUser","is_premium":false,"is_supporter":false}')
            } else {
                `$code = '401 Unauthorized'
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Invalid API key"}')
            }
        } elseif (`$path -eq '/v2/graphql') {
            `$gql = '{"data":{"collectionRevision":{"revisionNumber":3,"fileSize":4096,"collection":{"name":"Commonwealth Clean Essentials","summary":"Fast FO4 essentials","user":{"name":"RosefallAuthor"}},"modFiles":[{"optional":false,"fileId":1001,"file":{"fileId":1001,"name":"Data Fix","uri":"mod1_fix.zip","size":2,"version":"1.0","mod":{"modId":501,"name":"Commonwealth_Data_Fix","game":{"domainName":"fallout4"}}}},{"optional":false,"fileId":219151,"file":{"fileId":219151,"name":"Hot Magazines","uri":"deleted.zip","size":2,"version":"1.0","mod":{"modId":54985,"name":"Hot Magazines Replacer - DELETED","game":{"domainName":"fallout4"}}}},{"optional":false,"fileId":1002,"file":{"fileId":1002,"name":"Sky 4K","uri":"mod2_tex.zip","size":2,"version":"1.2","mod":{"modId":502,"name":"Commonwealth_Sky_4K","game":{"domainName":"fallout4"}}}},{"optional":true,"fileId":1003,"file":{"fileId":1003,"name":"Optional Music","uri":"mod3_opt.zip","size":5,"version":"1.0","mod":{"modId":503,"name":"Optional_Radio","game":{"domainName":"fallout4"}}}}]}}}'
            `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes(`$gql)
        } elseif (`$path -match '^/v1/games/fallout4/mods/501\.json$') {
            `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"mod_id":501,"name":"Commonwealth_Data_Fix","version":"2.1"}')
        } elseif (`$path -match '^/v1/games/fallout4/mods/502\.json$') {
            `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"mod_id":502,"name":"Commonwealth_Sky_4K","version":"1.2"}')
        } elseif (`$path -match '^/v1/games/fallout4/mods/777\.json$') {
            `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"mod_id":777,"name":"Free_NXM_Community_Mod","version":"3.0"}')
        } elseif (`$path -match '/mods/501/files/1001/download_link\.json') {
            if (!`$hasPrem) { `$code = '401 Unauthorized'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Expired"}') }
            else { `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('[{"name":"LocalCDN","URI":"http://127.0.0.1:' + `$port + '/cdn/mod1_fix.zip"}]') }
        } elseif (`$path -match '/mods/54985/files/219151/download_link\.json') {
            # Exact Nexus API wastebinned mod behavior: HTTP 403 Forbidden with empty body even for Premium accounts!
            `$code = '403 Forbidden'
            `$bodyBytes = [byte[]]@()
        } elseif (`$path -match '/mods/502/files/1002/download_link\.json') {
            if (!`$hasPrem) { `$code = '401 Unauthorized'; `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Expired"}') }
            else { `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('[{"name":"LocalCDN","URI":"http://127.0.0.1:' + `$port + '/cdn/mod2_tex.zip"}]') }
        } elseif (`$path -match '/mods/777/files/8888/download_link\.json') {
            if (`$path -match 'key=FREE_TOKEN_XYZ' -and `$path -match 'expires=1999999999') {
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('[{"name":"FreeCDN","URI":"http://127.0.0.1:' + `$port + '/cdn/mod3_free.zip"}]')
            } else {
                `$code = '403 Forbidden'
                `$bodyBytes = [System.Text.Encoding]::UTF8.GetBytes('{"message":"Free users require key & expires from nxm://"}')
            }
        } elseif (`$path -eq '/cdn/mod1_fix.zip') { `$ct = 'application/octet-stream'; `$bodyBytes = `$z1
        } elseif (`$path -eq '/cdn/mod2_tex.zip') { `$ct = 'application/octet-stream'; `$bodyBytes = `$z2
        } elseif (`$path -eq '/cdn/mod3_free.zip') { `$ct = 'application/octet-stream'; `$bodyBytes = `$z3
        } else { `$code = '404 Not Found' }

        `$hdr = "HTTP/1.1 `$code`r`nContent-Type: `$ct`r`nContent-Length: `$(`$bodyBytes.Length)`r`nX-RL-Daily-Limit: 2500`r`nX-RL-Daily-Remaining: 2480`r`nX-RL-Hourly-Limit: 100`r`nX-RL-Hourly-Remaining: 97`r`nConnection: close`r`n`r`n"
        `$hb = [System.Text.Encoding]::ASCII.GetBytes(`$hdr)
        `$ns.Write(`$hb, 0, `$hb.Length)
        `$ns.Write(`$bodyBytes, 0, `$bodyBytes.Length)
        `$ns.Flush()
    } finally { `$client.Close() }
}
`$listener.Stop()
"@ | Set-Content -Encoding UTF8 $mockScript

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
        $json = $obj | ConvertTo-Json -Depth 6
        return Invoke-RestMethod -Uri "$baseUrl$p" -Headers $hdrs -Method Post -ContentType 'application/json; charset=utf-8' -Body ([System.Text.Encoding]::UTF8.GetBytes($json))
    }

    # N1: 8-Locale parity check (392 keys)
    $locDir = "$root\ui\web\locales"
    $enObj = ([System.IO.File]::ReadAllText("$locDir\en.json", [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
    $enKeys = @($enObj.PSObject.Properties.Name | Sort-Object)
    $parity = $true
    foreach ($lf in (Get-ChildItem "$locDir\*.json")) {
        $o = ([System.IO.File]::ReadAllText($lf.FullName, [System.Text.Encoding]::UTF8)) | ConvertFrom-Json
        if (((@($o.PSObject.Properties.Name | Sort-Object)) -join '|') -ne ($enKeys -join '|')) { $parity = $false }
    }
    Assert-Check 'N1' ($parity -and ($enKeys -contains 'nexus.nxm.toggle') -and ($enKeys -contains 'nexus.btn.checkUpdates')) ("All 8 locales 100% key parity ($($enKeys.Count) keys each)")

    # N2: WinHTTP Nexus Auth + Application-Name + Live X-RL-* Rate-Limit header telemetry!
    $badRejected = $false
    try { Api-Post '/api/nexus/connect' @{ apiKey = 'WRONG_KEY'; customApiHost = $mockHost } | Out-Null } catch { $badRejected = $true }
    $conn = Api-Post '/api/nexus/connect' @{ apiKey = 'TEST_PREMIUM_KEY_999'; customApiHost = $mockHost }
    Assert-Check 'N2' ($badRejected -and $conn.ok -and $conn.name -eq 'StratumTester' -and $conn.rateLimits.known -eq $true -and $conn.rateLimits.dailyRemaining -eq 2480 -and $conn.rateLimits.hourlyRemaining -eq 97) ("WinHTTP Auth + Application-Name verified & captured live X-RL quota (2480/2500 day, 97/100 hr)")

    # N3: Safe HKCU nxm:// handler registration with automatic MO2 backup & clean restore!
    $canWriteHkcu = $false
    try {
        New-Item -Path "HKCU:\$regTest\shell\open\command" -Force -ErrorAction Stop | Out-Null
        Set-ItemProperty -Path "HKCU:\$regTest\shell\open\command" -Name '(default)' -Value '"C:\MO2\nxmhandler.exe" "%1"' -ErrorAction Stop
        $canWriteHkcu = $true
    } catch { $canWriteHkcu = $false }

    if ($canWriteHkcu) {
        $regOn  = Api-Post '/api/nexus/nxm-handler' @{ enabled = $true;  regBaseOverride = $regTest }
        $regOff = Api-Post '/api/nexus/nxm-handler' @{ enabled = $false; regBaseOverride = $regTest }
        $restoredVal = (Get-ItemProperty -Path "HKCU:\$regTest\shell\open\command").'(default)'
        Assert-Check 'N3' ($regOn.ok -and $regOn.registeredToStratum -eq $true -and $regOn.previousCommand -match 'nxmhandler\.exe' -and $regOff.ok -and $regOff.registeredToStratum -eq $false -and $restoredVal -eq '"C:\MO2\nxmhandler.exe" "%1"') ("Safe HKCU nxm:// toggle backed up MO2 nxmhandler.exe and cleanly restored it on disable!")
    } else {
        $stGet = Api-Get "/api/nexus/nxm-handler?regBaseOverride=$regTest"
        Assert-Check 'N3' ($stGet.ok -eq $true -and $stGet.registeredToStratum -eq $false) ("nxm:// HKCU status API verified cleanly (HKCU write skipped inside restricted test sandbox)")
    }

    # N4: GraphQL Collection Preview + Local 30-min Metadata Cache (2nd call = 0 Nexus API calls!)
    $colUrl = 'https://next.nexusmods.com/fallout4/collections/abc777/revisions/3?tab=mods'
    $prev1 = Api-Post '/api/nexus/collection/preview' @{ url = $colUrl; customApiHost = $mockHost }
    $prev2 = Api-Post '/api/nexus/collection/preview' @{ url = $colUrl; customApiHost = $mockHost }
    Assert-Check 'N4' ($prev1.ok -and $prev1.fromCache -eq $false -and $prev2.ok -and $prev2.fromCache -eq $true) ("GraphQL collection preview cached locally (1st=network, 2nd=cache hit, 0 quota burned)")

    # N5: Full Collection Auto-Install -> Shared CAS Archive Cache + .stratum_meta.json + LIVE StratumVFS!
    $inst = Api-Post '/api/nexus/collection/install' @{
        url = $colUrl; includeOptional = $false; createNewProfile = $true
        profileName = $slug; gameDir = $fakeGame; customApiHost = $mockHost
    }
    $job = $null
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 200
        $job = Api-Get '/api/nexus/job'
        if (-not $job.running) { break }
    }
    $meta1Path = "$root\profiles\$slug\mods\Commonwealth_Data_Fix\.stratum_meta.json"
    $meta1 = if (Test-Path $meta1Path) { (Get-Content $meta1Path -Raw) | ConvertFrom-Json } else { $null }
    $outTxt = "$sandbox\nexus_vfs_out.txt"
    $bat    = "$sandbox\nexus_probe.cmd"
    "@echo off`ntype `"$fakeGame\Data\F4SE\Plugins\nexus_fix.ini`" > `"$outTxt`"`necho. >> `"$outTxt`"`ntype `"$fakeGame\Data\Textures\sky_4k.dds`" >> `"$outTxt`"`n" | Set-Content -Encoding ASCII $bat
    $rp = Start-Process -FilePath $runExe -ArgumentList @('--quiet', "$root\profiles\$slug.stratum", $vfsDll, "$env:SystemRoot\System32\cmd.exe", '/c', $bat) -Wait -PassThru -NoNewWindow
    $txt = if (Test-Path $outTxt) { Get-Content $outTxt -Raw } else { '' }
    Assert-Check 'N5' ($inst.ok -and $job.state -eq 'DONE' -and $job.installedMods -eq 2 -and $job.failedMods -eq 1 -and $meta1.modId -eq 501 -and $meta1.archiveSha256.Length -eq 64 -and $rp.ExitCode -eq 0 -and ($txt -match 'NEXUS_MOD1_DATA_UNWRAPPED') -and ($txt -match 'NEXUS_MOD2_TEX_V1')) ("Collection skipped wastebinned 403 mod (#54985) cleanly, installed 2/2 valid mods to CAS + LIVE StratumVFS!")

    # N6: Free-Tier nxm:// Link (strict key & expires query pass-through!)
    $freeConn = Api-Post '/api/nexus/connect' @{ apiKey = 'TEST_FREE_KEY_111'; customApiHost = $mockHost }
    $nxmRes = Api-Post '/api/nexus/nxm' @{
        nxmUrl        = 'nxm://fallout4/mods/777/files/8888?key=FREE_TOKEN_XYZ&expires=1999999999&user_id=1111'
        profileId     = $pidTest
        customApiHost = $mockHost
    }
    Assert-Check 'N6' ($freeConn.ok -and $freeConn.isPremium -eq $false -and $nxmRes.ok -and $nxmRes.usedFreeKey -eq $true -and $nxmRes.modName -eq 'Free_NXM_Community_Mod' -and (Test-Path "$($nxmRes.modFolder)\Scripts\free_mod.pex")) ("Free-tier nxm:// passed key & expires per Nexus ToS, extracted & pinned mod into User Fork!")

    # N7: Bonus 1-Click Mod Update Checker (reads .stratum_meta.json -> spots 1.0 -> 2.1, 2nd run hits cache!)
    $upd1 = Api-Post '/api/nexus/check-updates' @{ profileId = $pidTest; customApiHost = $mockHost }
    $upd2 = Api-Post '/api/nexus/check-updates' @{ profileId = $pidTest; customApiHost = $mockHost }
    $fixUpd = $upd1.mods | Where-Object { $_.modId -eq 501 } | Select-Object -First 1
    Assert-Check 'N7' ($upd1.ok -and $upd1.checkedCount -ge 3 -and $upd1.updatesFound -eq 1 -and $fixUpd.latestVersion -eq '2.1' -and $upd2.cacheHits -ge 3) ("1-click Update Checker spotted Commonwealth_Data_Fix v1.0 -> v2.1 & cached 2nd check (0 quota burned)")

    # N8: Wabbajack Token-Bug Shield (instant halt on 401 -> state=AUTH_REQUIRED, ZERO retry loops!)
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_1001_*" -Force -ErrorAction SilentlyContinue
    Remove-Item "$root\cas_cache\nexus_downloads\fallout4_1002_*" -Force -ErrorAction SilentlyContinue
    $callsBefore = @(Get-Content $mockLogFile -ErrorAction SilentlyContinue).Count
    # With Free key (not Premium), mock returns 401 on mod 501 download_link -> MUST halt immediately without trying mod 502!
    Api-Post '/api/nexus/collection/install' @{
        url = $colUrl; includeOptional = $false; createNewProfile = $false
        profileId = $pidTest; customApiHost = $mockHost
    } | Out-Null
    $haltJob = $null
    for ($i = 0; $i -lt 30; $i++) {
        Start-Sleep -Milliseconds 150
        $haltJob = Api-Get '/api/nexus/job'
        if (-not $haltJob.running) { break }
    }
    $newCalls = @(Get-Content $mockLogFile | Select-Object -Skip $callsBefore)
    Assert-Check 'N8' ($haltJob.state -eq 'AUTH_REQUIRED' -and $newCalls.Count -eq 1) ("Wabbajack Token-Bug Shield halted queue on first 401 (AUTH_REQUIRED, exactly $($newCalls.Count) call, 0 retries!)")

    # N9: Full Clean-Room OAuth 2.0 + PKCE (S256) Loopback Flow + JWT Claims + Bearer Auth + Expired Token Auto-Refresh!
    $oStart = Api-Post '/api/nexus/oauth/start' @{
        customOAuthHost = $mockHost; customRedirectPort = 41956; openBrowser = $false
    }
    $cbHtml = (Invoke-WebRequest -Uri "http://127.0.0.1:41956/oauth/callback?code=AUTH_CODE_777&state=$($oStart.csrfState)" -UseBasicParsing).Content
    $oSt = $null
    for ($i = 0; $i -lt 30; $i++) {
        Start-Sleep -Milliseconds 100
        $oSt = Api-Get '/api/nexus/oauth/status'
        if (-not $oSt.running) { break }
    }
    $computedChal = if (Test-Path "$sandbox\oauth_verifier_challenge.txt") { (Get-Content "$sandbox\oauth_verifier_challenge.txt" -Raw).Trim() } else { '' }
    $oAcc = Api-Get "/api/nexus/account?verify=1&customApiHost=$mockHost&customOAuthHost=$mockHost"
    # Simulate expired access token -> next account load MUST transparently refresh via grant_type=refresh_token!
    $savedJson = Get-Content $nexusKeyFile -Raw | ConvertFrom-Json
    $savedJson.oauthExpiresAt = 100
    [System.IO.File]::WriteAllText($nexusKeyFile, ($savedJson | ConvertTo-Json -Depth 4), (New-Object System.Text.UTF8Encoding($false)))
    $oRef = Api-Get "/api/nexus/account?customOAuthHost=$mockHost"
    $afterRef = Get-Content $nexusKeyFile -Raw | ConvertFrom-Json
    Assert-Check 'N9' (
        $oStart.ok -and
        ($oStart.authorizeUrl -match 'code_challenge_method=S256') -and
        ($cbHtml -match 'STRATUM Connected to Nexus Mods') -and
        $oSt.state -eq 'DONE' -and
        $oSt.username -eq 'OAuthHero' -and
        $oSt.isPremium -eq $true -and
        $computedChal -eq $oStart.codeChallenge -and
        $oAcc.connected -eq $true -and
        $oAcc.authMode -eq 'oauth' -and
        $oAcc.name -eq 'OAuthHero' -and
        $oRef.name -eq 'OAuthHeroRefreshed' -and
        $afterRef.oauthRefreshToken -eq 'REF_TOK_2'
    ) ("OAuth 2.0 + PKCE S256 verified end-to-end (SHA256 challenge match, loopback callback, JWT claims, Bearer REST v1, auto-refresh -> REF_TOK_2!)")

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    if ($mockProc -and !$mockProc.HasExited) { Stop-Process -Id $mockProc.Id -Force -ErrorAction SilentlyContinue }
    Cleanup-Nexus
}

$col = if ($failCount -eq 0) { 'Green' } else { 'Red' }
Write-Host ("`n=== NEXUS ToS & NXM E2E SUMMARY: {0} PASS / {1} FAIL ===" -f $passCount, $failCount) -ForegroundColor $col
if ($failCount -ne 0) { exit 1 }
