$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$ws       = 'D:\StratumWorkspace'
$uiExe    = Join-Path $ws 'build\StratumUI.exe'
$urlFile  = Join-Path $ws 'ui\server_url.txt'
$secFile  = Join-Path $ws 'stratum.deploy.secret.json'
$nexFile  = Join-Path $ws 'stratum.nexus.json'
$stageDir = Join-Path $ws 'update_staging'
$tmpRoot  = Join-Path $ws 'tests\_tmp_beta_infra'

$pass = 0
$fail = 0
function Assert-True($cond, $msg) {
    if ($cond) { Write-Host "[PASS] $msg" -ForegroundColor Green; $script:pass++ }
    else       { Write-Host "[FAIL] $msg" -ForegroundColor Red;   $script:fail++ }
}

Write-Host "=== STRATUM v1.0.1 Beta Infrastructure (Feedback + Sanitizer + OTA + Cloud R2) E2E Suite ===" -ForegroundColor Cyan

$origUrlContent = if (Test-Path $urlFile) { [IO.File]::ReadAllText($urlFile) } else { $null }
$mockProc = $null
$uiProc   = $null

try {
    if (Test-Path $tmpRoot)  { Remove-Item $tmpRoot  -Recurse -Force }
    if (Test-Path $stageDir) { Get-ChildItem $stageDir -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue }
    New-Item -ItemType Directory -Path "$tmpRoot\zip_src\ui\web" -Force | Out-Null

    # Create a miniature valid OTA test ZIP with StratumUI.exe + index.html
    Copy-Item $uiExe "$tmpRoot\zip_src\StratumUI.exe" -Force
    [IO.File]::WriteAllText("$tmpRoot\zip_src\ui\web\index.html", "<!-- ota-test -->", [Text.UTF8Encoding]::new($false))
    $testZip = "$tmpRoot\STRATUM_v1.0.2_x64.zip"
    Compress-Archive -Path "$tmpRoot\zip_src\*" -DestinationPath $testZip -Force
    $testZipSha  = (Get-FileHash $testZip -Algorithm SHA256).Hash.ToLowerInvariant()
    $testZipSize = (Get-Item $testZip).Length

    # Write local Node.js mock server for isolated sanitizer + OTA tests
    $mockJs = @'
const http = require("http");
const fs = require("fs");
const zipPath = process.argv[2];
const zipSha  = process.argv[3];
const zipSize = Number(process.argv[4]);
const captureFile = process.argv[5];
const portFile    = process.argv[6];

const server = http.createServer((req, res) => {
  if (req.method === "POST" && req.url === "/v1/feedback") {
    let body = "";
    req.on("data", c => body += c);
    req.on("end", () => {
      fs.writeFileSync(captureFile, body, "utf8");
      res.writeHead(201, { "Content-Type": "application/json; charset=utf-8" });
      res.end(JSON.stringify({ ok: true, ticketId: "STR-MOCK-000001", key: "mock/STR-MOCK-000001.json" }));
    });
    return;
  }
  if (req.method === "GET" && req.url === "/v1/releases/beta/latest.json") {
    res.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
    res.end(JSON.stringify({
      version: "9.9.9",
      channel: "beta",
      publishedAt: "2026-12-01T21:00:00Z",
      sha256: zipSha,
      sizeBytes: zipSize,
      downloadUrl: `http://127.0.0.1:${server.address().port}/v1/releases/beta/STRATUM_v9.9.9_x64.zip`,
      changelogRu: "Mock v9.9.9 changelog",
      changelogEn: "Mock v9.9.9 changelog"
    }));
    return;
  }
  if (req.method === "GET" && req.url === "/v1/releases/same/latest.json") {
    res.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
    res.end(JSON.stringify({
      version: "1.0.0",
      channel: "same",
      publishedAt: "2026-12-01T21:00:00Z",
      sha256: zipSha,
      sizeBytes: zipSize,
      downloadUrl: `http://127.0.0.1:${server.address().port}/v1/releases/beta/STRATUM_v9.9.9_x64.zip`,
      changelogRu: "Current version",
      changelogEn: "Current version"
    }));
    return;
  }
  if (req.method === "GET" && req.url === "/v1/releases/beta/STRATUM_v9.9.9_x64.zip") {
    res.writeHead(200, { "Content-Type": "application/zip", "Content-Length": String(zipSize) });
    fs.createReadStream(zipPath).pipe(res);
    return;
  }
  res.writeHead(404, { "Content-Type": "application/json" });
  res.end(JSON.stringify({ ok: false, error: "not_found" }));
});
server.listen(0, "127.0.0.1", () => {
  fs.writeFileSync(portFile, String(server.address().port), "utf8");
});
'@
    $mockJsPath  = "$tmpRoot\mock_server.js"
    $captureFile = "$tmpRoot\captured_feedback.json"
    $portFile    = "$tmpRoot\mock_port.txt"
    [IO.File]::WriteAllText($mockJsPath, $mockJs, [Text.UTF8Encoding]::new($false))

    $mockProc = Start-Process -FilePath "node" -ArgumentList @($mockJsPath, $testZip, $testZipSha, "$testZipSize", $captureFile, $portFile) -PassThru -WindowStyle Hidden
    $dl = (Get-Date).AddSeconds(8)
    while (!(Test-Path $portFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 100 }
    if (!(Test-Path $portFile)) { throw "Mock server failed to start" }
    $mockPort = (Get-Content $portFile -Raw).Trim()
    $mockBase = "http://127.0.0.1:$mockPort"

    # Launch isolated --server-only StratumUI.exe (wait until server_url.txt updates!)
    if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
    $uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden
    $dl2 = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl2) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile)) { throw "StratumUI.exe --server-only did not publish server_url.txt" }
    $uri  = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }

    # ---- T1: Version Metadata in /api/settings ----
    $cfg = Invoke-RestMethod -Uri "$base/api/settings" -Headers $hdrs
    $verExpected = (Get-Content "$ws\VERSION.txt" -Raw).Trim()
    Assert-True ($cfg.system.stratumSemver -eq $verExpected -and $cfg.system.stratumVersion -eq "$verExpected-beta" -and $cfg.system.otaChannel -eq "beta") `
        "T1: /api/settings exposes stratumVersion=$($cfg.system.stratumVersion), semver=$($cfg.system.stratumSemver), channel=$($cfg.system.otaChannel)"

    # ---- T2: Feedback Privacy Sanitizer (Mock Server) ----
    $realKey = ""
    if (Test-Path $nexFile) {
        $nj = Get-Content $nexFile -Raw | ConvertFrom-Json
        if ($nj.apiKey) { $realKey = [string]$nj.apiKey }
    }
    $fakeSecret = if ($realKey.Length -ge 8) { $realKey } else { "TEST_KEY_NOT_FOUND" }
    $probeMsg = "Diagnostic leak check path=C:\Users\$($env:USERNAME)\Desktop\secret.txt key=$fakeSecret"
    $fbBody = @{
        category = "bug"
        message = $probeMsg
        contact = "user_$($env:USERNAME)"
        includeDiagnostics = $true
        customApiBase = $mockBase
    } | ConvertTo-Json -Depth 4
    $fbResp = Invoke-RestMethod -Method Post -Uri "$base/api/feedback/send" -Headers $hdrs -ContentType "application/json; charset=utf-8" -Body ([Text.Encoding]::UTF8.GetBytes($fbBody))
    Assert-True ($fbResp.ok -eq $true -and $fbResp.ticketId -eq "STR-MOCK-000001") "T2a: POST /api/feedback/send delivered payload cleanly (ticket=$($fbResp.ticketId))"

    $capturedRaw = [IO.File]::ReadAllText($captureFile, [Text.UTF8Encoding]::new($false))
    $keyLeaked = ($realKey.Length -ge 8) -and ($capturedRaw.IndexOf($realKey, [StringComparison]::OrdinalIgnoreCase) -ge 0)
    $keyRedacted = ($realKey.Length -lt 8) -or ($capturedRaw -match '<REDACTED_NEXUS_KEY>')
    $userPathLeaked = $capturedRaw.IndexOf("C:\Users\$($env:USERNAME)", [StringComparison]::OrdinalIgnoreCase) -ge 0
    $userRedacted = $capturedRaw -match '%USERPROFILE%'
    $capJson = $capturedRaw | ConvertFrom-Json
    Assert-True ((-not $keyLeaked) -and $keyRedacted -and (-not $userPathLeaked) -and $userRedacted -and $capJson.diagnostics.stratumSemver -eq $verExpected) `
        "T2b: Privacy sanitizer redacted Nexus API key & Windows username path (0 leaked bytes)"

    # ---- T2c: Local /api/feedback/preview + OAuth Bearer Redaction + Zero-PII v1.2.2 Diagnostics ----
    $fakeBearer = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.FAKE_OAUTH_SECRET_PAYLOAD_987654321"
    $prevBody = @{
        category = "collection"
        message = "Preview check Bearer $fakeBearer path=C:\Users\$($env:USERNAME)\test.txt"
        contact = ""
        includeDiagnostics = $true
        uiMode = "player"
        activeView = "collections"
        jsErrors = @("[app.js:42] Token leak test Bearer $fakeBearer")
    } | ConvertTo-Json -Depth 4
    $prevResp = Invoke-RestMethod -Method Post -Uri "$base/api/feedback/preview" -Headers $hdrs -ContentType "application/json; charset=utf-8" -Body ([Text.Encoding]::UTF8.GetBytes($prevBody))
    $prevRaw = $prevResp | ConvertTo-Json -Depth 8
    $bearerLeaked = $prevRaw.IndexOf($fakeBearer, [StringComparison]::OrdinalIgnoreCase) -ge 0
    $bearerRedacted = ($prevResp.payload.message -match '<REDACTED_TOKEN>') -and ($prevResp.payload.message -match '%USERPROFILE%')
    $hasOsVer = ($prevResp.payload.diagnostics.osVersion -match '^Windows ')
    $hasAuthMode = ($prevResp.payload.diagnostics.nexusAuthMode -in @('oauth','apikey','none'))
    $hasUiMode = ($prevResp.payload.diagnostics.uiMode -eq 'player' -and $prevResp.payload.diagnostics.activeView -eq 'collections')
    $hasJsErr = (@($prevResp.payload.diagnostics.recentJsErrors).Count -eq 1 -and ($prevResp.payload.diagnostics.recentJsErrors[0] -match '<REDACTED_TOKEN>'))
    Assert-True ($prevResp.ok -eq $true -and (-not $bearerLeaked) -and $bearerRedacted -and $hasOsVer -and $hasAuthMode -and $hasUiMode -and $hasJsErr) `
        "T2c: /api/feedback/preview works locally with OS=$($prevResp.payload.diagnostics.osVersion), authMode=$($prevResp.payload.diagnostics.nexusAuthMode), Bearer redacted"

    # ---- T3: Live Cloud Proof against https://api.stratum-core.com ----
    $health = Invoke-RestMethod -Uri "https://api.stratum-core.com/v1/health"
    Assert-True ($health.ok -eq $true -and $health.service -eq "stratum-beta-api") "T3a: Live Cloudflare Worker health OK (host=$($health.host))"

    $unauthStatus = 0
    try {
        Invoke-RestMethod -Uri "https://api.stratum-core.com/v1/admin/feedback" -ErrorAction Stop | Out-Null
    } catch {
        if ($_.Exception.Response) { $unauthStatus = [int]$_.Exception.Response.StatusCode }
    }
    Assert-True ($unauthStatus -eq 401) "T3b: Private R2 admin feedback endpoint rejects unauthenticated requests with HTTP 401 (got $unauthStatus)"

    $liveBody = @{
        category = "other"
        message = "STRATUM v$verExpected automated beta infrastructure E2E self-test (safe to archive)"
        contact = "qa-bot"
        includeDiagnostics = $true
    } | ConvertTo-Json -Depth 4
    $liveResp = Invoke-RestMethod -Method Post -Uri "$base/api/feedback/send" -Headers $hdrs -ContentType "application/json; charset=utf-8" -Body ([Text.Encoding]::UTF8.GetBytes($liveBody))
    Assert-True ($liveResp.ok -eq $true -and $liveResp.ticketId -match '^STR-\d{8}-[A-F0-9]{6}$') `
        "T3c: Live StratumUI.exe -> api.stratum-core.com -> R2 stratum-feedback created ticket $($liveResp.ticketId)"

    $sec = Get-Content $secFile -Raw | ConvertFrom-Json
    $adminHdrs = @{ 'X-Stratum-Admin' = [string]$sec.adminToken }
    $adminList = Invoke-RestMethod -Uri "https://api.stratum-core.com/v1/admin/feedback?limit=50" -Headers $adminHdrs
    $foundInR2 = @($adminList.items | Where-Object { $_.key -eq $liveResp.key }).Count -ge 1
    $fetchedTicket = Invoke-RestMethod -Uri ("https://api.stratum-core.com/v1/admin/feedback/" + $liveResp.key) -Headers $adminHdrs
    Assert-True ($foundInR2 -and $fetchedTicket.ticketId -eq $liveResp.ticketId -and $fetchedTicket.diagnosticsIncluded -eq $true) `
        "T3d: Admin verified ticket $($liveResp.ticketId) persisted in private R2 stratum-feedback bucket"

    # ---- T4: OTA Check (Newer Version vs Up-to-Date) ----
    $chkNew = Invoke-RestMethod -Uri ("$base/api/updater/check?channel=beta&customApiBase=" + [Uri]::EscapeDataString($mockBase)) -Headers $hdrs
    $chkSame = Invoke-RestMethod -Uri ("$base/api/updater/check?channel=same&customApiBase=" + [Uri]::EscapeDataString($mockBase)) -Headers $hdrs
    Assert-True ($chkNew.ok -eq $true -and $chkNew.updateAvailable -eq $true -and $chkNew.latestVersion -eq "9.9.9" -and $chkSame.ok -eq $true -and $chkSame.updateAvailable -eq $false) `
        "T4: /api/updater/check semver comparison works (9.9.9 -> updateAvailable=true, 1.0.0 -> false)"

    # ---- T5a: OTA Apply SHA-256 Tamper Rejection ----
    $badSha = ("0" * 64)
    $applyBad = @{
        downloadUrl = $chkNew.downloadUrl
        sha256 = $badSha
        version = "1.0.2"
        dryRun = $true
    } | ConvertTo-Json
    Invoke-RestMethod -Method Post -Uri "$base/api/updater/apply" -Headers $hdrs -ContentType "application/json" -Body $applyBad | Out-Null
    $dlBad = (Get-Date).AddSeconds(15)
    $stBad = $null
    do {
        Start-Sleep -Milliseconds 150
        $stBad = Invoke-RestMethod -Uri "$base/api/updater/status" -Headers $hdrs
    } while ($stBad.running -and (Get-Date) -lt $dlBad)
    Assert-True ($stBad.done -eq $true -and $stBad.ok -eq $false -and $stBad.error -eq "sha256_mismatch") `
        "T5a: OTA hardware CNG SHA-256 verifier rejected tampered archive (error=$($stBad.error))"

    # ---- T5b: OTA Apply Valid Archive -> Staging Script & Safe Backup ----
    $applyGood = @{
        downloadUrl = $chkNew.downloadUrl
        sha256 = $testZipSha
        version = "1.0.2"
        dryRun = $true
    } | ConvertTo-Json
    Invoke-RestMethod -Method Post -Uri "$base/api/updater/apply" -Headers $hdrs -ContentType "application/json" -Body $applyGood | Out-Null
    $dlGood = (Get-Date).AddSeconds(20)
    $stGood = $null
    do {
        Start-Sleep -Milliseconds 150
        $stGood = Invoke-RestMethod -Uri "$base/api/updater/status" -Headers $hdrs
    } while ($stGood.running -and (Get-Date) -lt $dlGood)
    $cmdExists = ($stGood.stagingScript -and (Test-Path $stGood.stagingScript))
    $cmdText   = if ($cmdExists) { [IO.File]::ReadAllText($stGood.stagingScript) } else { "" }
    $hasRollback = ($cmdText -match 'rollback_prev') -and ($cmdText -match 'if errorlevel 1 goto :rollback') -and ($cmdText -match ':rollback') -and ($cmdText -match 'last_ota_result\.json')
    $preservesUserData = ($cmdText -notmatch 'profiles\\') -and ($cmdText -notmatch 'cas_cache') -and ($cmdText -notmatch 'stratum\.nexus')
    Assert-True ($stGood.done -eq $true -and $stGood.ok -eq $true -and $stGood.readyToRestart -eq $true -and $cmdExists -and $hasRollback -and $preservesUserData) `
        "T5b: OTA downloaded, verified CNG SHA-256, extracted StratumUI.exe & staged atomic error-checked rollback updater (user data untouched)"

    # ---- T5c: OTA ECDSA P-256 Tampered Signature Rejection (HTTP 403) ----
    $tamperSigStatus = 0
    $tamperSigBody = ""
    try {
        $badSigReq = @{
            downloadUrl = $chkNew.downloadUrl
            sha256 = $testZipSha
            version = "9.9.9"
            channel = "beta"
            sizeBytes = $testZipSize
            signature = ("ab" * 64)
            requireSignature = $true
            dryRun = $true
        } | ConvertTo-Json
        Invoke-RestMethod -Method Post -Uri "$base/api/updater/apply" -Headers $hdrs -ContentType "application/json" -Body $badSigReq -ErrorAction Stop | Out-Null
    } catch {
        if ($_.Exception.Response) {
            $tamperSigStatus = [int]$_.Exception.Response.StatusCode
            if ($_.ErrorDetails -and $_.ErrorDetails.Message) {
                $tamperSigBody = [string]$_.ErrorDetails.Message
            } else {
                $st = $_.Exception.Response.GetResponseStream()
                if ($st -and $st.CanSeek) { $st.Position = 0 }
                if ($st) { $tamperSigBody = (New-Object System.IO.StreamReader($st)).ReadToEnd() }
            }
        }
    }
    Assert-True ($tamperSigStatus -eq 403 -and $tamperSigBody -match 'invalid_ota_signature') `
        "T5c: OTA CNG ECDSA P-256 verifier rejected forged manifest signature with HTTP 403 ($tamperSigBody)"

    # ---- T5d: Real Windows CNG ECDSA P-256 Signature Acceptance (when developer signing key is present) ----
    $otaKeyName = 'Stratum.OTA.ReleaseSigning.ECDSA256.v1'
    $cngProv = [System.Security.Cryptography.CngProvider]::MicrosoftSoftwareKeyStorageProvider
    if ([System.Security.Cryptography.CngKey]::Exists($otaKeyName, $cngProv)) {
        $ck = [System.Security.Cryptography.CngKey]::Open($otaKeyName, $cngProv)
        $ec = New-Object System.Security.Cryptography.ECDsaCng($ck)
        $ec.HashAlgorithm = [System.Security.Cryptography.CngAlgorithm]::Sha256
        $canon = "STRATUM-OTA-V1`n9.9.9`nbeta`n$testZipSha`n$testZipSize`n$($chkNew.downloadUrl)"
        $realSigHex = [BitConverter]::ToString($ec.SignData([Text.Encoding]::UTF8.GetBytes($canon))).Replace('-', '').ToLowerInvariant()
        $ec.Dispose(); $ck.Dispose()

        $goodSigReq = @{
            downloadUrl = $chkNew.downloadUrl
            sha256 = $testZipSha
            version = "9.9.9"
            channel = "beta"
            sizeBytes = $testZipSize
            signature = $realSigHex
            requireSignature = $true
            dryRun = $true
        } | ConvertTo-Json
        $sigStart = Invoke-RestMethod -Method Post -Uri "$base/api/updater/apply" -Headers $hdrs -ContentType "application/json" -Body $goodSigReq
        $dlSig = (Get-Date).AddSeconds(20)
        $stSig = $null
        do {
            Start-Sleep -Milliseconds 150
            $stSig = Invoke-RestMethod -Uri "$base/api/updater/status" -Headers $hdrs
        } while ($stSig.running -and (Get-Date) -lt $dlSig)
        Assert-True ($sigStart.ok -eq $true -and $stSig.done -eq $true -and $stSig.ok -eq $true) `
            "T5d: Real Windows CNG ECDSA P-256 signed OTA manifest verified & accepted cleanly"
    }

    # ---- T5e: Post-Restart /api/updater/last-result one-shot consumption ----
    [IO.File]::WriteAllText("$stageDir\last_ota_result.json", '{"ok":true,"rolledBack":false,"version":"1.3.0","error":""}', [Text.UTF8Encoding]::new($false))
    $lr1 = Invoke-RestMethod -Uri "$base/api/updater/last-result" -Headers $hdrs
    $lr2 = Invoke-RestMethod -Uri "$base/api/updater/last-result" -Headers $hdrs
    Assert-True ($lr1.present -eq $true -and $lr1.ok -eq $true -and $lr1.version -eq "1.3.0" -and $lr2.present -eq $false) `
        "T5e: /api/updater/last-result reports post-restart OTA outcome once and auto-consumes cleanly"

    # ---- T6: WebView2 UI Assets & Scroll-Jump Guard Verification ----
    $html = [IO.File]::ReadAllText("$ws\ui\web\index.html")
    $css  = [IO.File]::ReadAllText("$ws\ui\web\styles.css")
    $js   = [IO.File]::ReadAllText("$ws\ui\web\app.js")
    $uiOk = ($html -match 'id="topFeedbackBtn"') -and ($html -match 'class="ota-top-pill" id="topUpdatePill"') -and ($html -match 'id="feedbackStage"') -and ($html -match 'id="fbPreviewToggleBtn"') -and ($html -match 'id="fbPreviewBox"') -and ($html -match 'settings\.privacy\.title') -and ($html -match 'id="hwLiveWidget"') -and ($html -match 'id="hwWaveCanvas"') -and ($html -match 'id="otaStage"') -and ($html -match 'id="btnCheckUpdatesNow"') `
            -and ($css -match 'overflow:\s*clip;') -and ($css -match '(?s)\.settings-stage\s*\{\s*position:\s*fixed;') `
            -and ($js -match '/api/feedback/send') -and ($js -match '/api/feedback/preview') -and ($js -match '/api/updater/check') -and ($js -match '/api/updater/apply') -and ($js -match 'preventScroll:\s*true') -and ($js -match 'syncTopUpdatePill') -and ($js -match 'applyHardwareTelemetry')
    Assert-True $uiOk "T6: WebView2 UI has topUpdatePill, fixed Feedback/OTA modals, JSON preview, and live Hardware monitor wired cleanly"

    # ---- T7: Native C++20 Live Hardware Telemetry (CPU, RAM, GPU 3D, VRAM GB/%) ----
    $tel1 = Invoke-RestMethod -Uri "$base/api/telemetry" -Headers $hdrs
    Start-Sleep -Milliseconds 900
    $tel2 = Invoke-RestMethod -Uri "$base/api/telemetry" -Headers $hdrs
    $hw = $tel2.hw
    $hwOk = ($null -ne $hw) -and ($hw.ramTotalMB -ge 2048) -and ($hw.ramPercent -ge 1 -and $hw.ramPercent -le 100) `
            -and ($hw.cpuPercent -ge 0 -and $hw.cpuPercent -le 100) -and ($hw.gpuAvailable -eq $true) `
            -and ($hw.vramTotalMB -ge 1024) -and ($hw.vramUsedMB -gt 0) -and ($hw.vramPercent -ge 0 -and $hw.vramPercent -le 100)
    Assert-True $hwOk ("T7: Live HW Monitor OK — GPU={0} VRAM={1}/{2}MB ({3}%) GPU3D={4}% CPU={5}% RAM={6}/{7}MB ({8}%)" -f $hw.gpuShortName, $hw.vramUsedMB, $hw.vramTotalMB, $hw.vramPercent, $hw.gpuPercent, $hw.cpuPercent, $hw.ramUsedMB, $hw.ramTotalMB, $hw.ramPercent)

} finally {
    if ($uiProc   -and !$uiProc.HasExited)   { Stop-Process -Id $uiProc.Id   -Force -ErrorAction SilentlyContinue }
    if ($mockProc -and !$mockProc.HasExited) { Stop-Process -Id $mockProc.Id -Force -ErrorAction SilentlyContinue }
    if ($null -ne $origUrlContent) {
        [IO.File]::WriteAllText($urlFile, $origUrlContent)
    } else {
        Remove-Item $urlFile -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $stageDir) { Remove-Item $stageDir -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path $tmpRoot)  { Remove-Item $tmpRoot  -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ""
Write-Host ("=== Beta Infrastructure E2E Summary: {0} PASS / {1} FAIL ===" -f $pass, $fail) -ForegroundColor ($(if ($fail -eq 0) { 'Green' } else { 'Red' }))
if ($fail -gt 0) { exit 1 }
