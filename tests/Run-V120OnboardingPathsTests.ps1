$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$root    = 'D:\StratumWorkspace'
$uiExe   = "$root\build\StratumUI.exe"
$urlFile = "$root\ui\server_url.txt"
$cfgFile = "$root\stratum.settings.json"
$sandbox = "$root\tests\v120_paths_sandbox"

$hadCfg   = Test-Path $cfgFile
$savedCfg = if ($hadCfg) { [System.IO.File]::ReadAllText($cfgFile, [System.Text.Encoding]::UTF8) } else { $null }

$pass = 0; $fail = 0
function Assert-Check($id, $cond, $msg) {
    if ($cond) { Write-Host ("[PASS] {0}: {1}" -f $id, $msg) -ForegroundColor Green; $script:pass++ }
    else       { Write-Host ("[FAIL] {0}: {1}" -f $id, $msg) -ForegroundColor Red;   $script:fail++ }
}

function Cleanup-Sandbox {
    if (Test-Path $sandbox) { Remove-Item $sandbox -Recurse -Force -ErrorAction SilentlyContinue }
    if ($hadCfg) { [System.IO.File]::WriteAllText($cfgFile, $savedCfg, (New-Object System.Text.UTF8Encoding($false))) }
    else { Remove-Item $cfgFile -Force -ErrorAction SilentlyContinue }
}
Cleanup-Sandbox

Write-Host '=== STRATUM v1.2.0 Onboarding, Configurable Paths & Custom Game Dir E2E Suite ===' -ForegroundColor Cyan

# Prepare isolated folders and two mock game directories (FO4 vA and FO4 vB)
$customProfDir = "$sandbox\CustomData\profiles"
$customCasDir  = "$sandbox\CustomData\downloads_cache"
$gameDirA      = "$sandbox\Games\FO4_CopyA"
$gameDirB      = "$sandbox\Games\FO4_CopyB"
$emptyGameDir  = "$sandbox\Games\EmptyFolder"
foreach ($d in @($customProfDir, $customCasDir, "$gameDirA\Data", "$gameDirB\Data", $emptyGameDir)) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}
'stubA' | Set-Content "$gameDirA\Fallout4.exe"
'stubB' | Set-Content "$gameDirB\Fallout4.exe"

if (Test-Path $urlFile) { Remove-Item $urlFile -Force }
$uiProc = Start-Process -FilePath $uiExe -ArgumentList '--server-only' -PassThru -WindowStyle Hidden

try {
    $dl = (Get-Date).AddSeconds(12)
    while (!(Test-Path $urlFile) -and (Get-Date) -lt $dl) { Start-Sleep -Milliseconds 150 }
    if (!(Test-Path $urlFile)) { throw "StratumUI.exe failed to start" }

    $uri  = [Uri]((Get-Content $urlFile -Raw).Trim())
    $base = "{0}://{1}:{2}" -f $uri.Scheme, $uri.Host, $uri.Port
    $hdrs = @{ 'X-Stratum-Token' = ($uri.Query -replace '^\?token=', '') }
    function Api-Get($p) { return Invoke-RestMethod -Uri "$base$p" -Headers $hdrs -Method Get }
    function Api-Post($p, $obj) {
        $json = $obj | ConvertTo-Json -Depth 6
        return Invoke-RestMethod -Uri "$base$p" -Headers $hdrs -Method Post -ContentType 'application/json; charset=utf-8' -Body ([System.Text.Encoding]::UTF8.GetBytes($json))
    }

    # P1: GET /api/storage/drives reports fixed drives with freeBytes & recommended drive
    $drv = Api-Get '/api/storage/drives'
    $rec = @($drv.drives | Where-Object { $_.recommended -eq $true })
    Assert-Check 'P1' ($drv.ok -and $drv.drives.Count -ge 1 -and $rec.Count -eq 1 -and $rec[0].freeBytes -gt 0) ("Storage drives discovered ($($drv.drives.Count) fixed drives, recommended=$($rec[0].letter))")

    # P2: POST /api/storage/paths redirects new profiles & CAS cache to custom directory cleanly
    $sp = Api-Post '/api/storage/paths' @{ profilesDir = $customProfDir; casCacheDir = $customCasDir }
    $cp = Api-Post '/api/engines/create-profile' @{ engineId = 'fallout4'; gameDir = $gameDirA; profileName = 'v120_custom_loc' }
    $inCustom = Test-Path "$customProfDir\v120_custom_loc.stratum"
    $profs    = Api-Get '/api/profiles'
    $foundP   = @($profs.profiles | Where-Object { $_.id -eq 'custom-v120_custom_loc' })
    Assert-Check 'P2' ($sp.ok -and $cp.ok -and $inCustom -and $foundP.Count -eq 1) ("Custom profilesDir honored: created & discovered profile strictly inside $customProfDir")

    # P3: POST /api/games/set-path rejects folder without .exe and persists valid custom game dir
    $badCaught = $false
    try { Api-Post '/api/games/set-path' @{ engineId = 'fallout4'; gameDir = $emptyGameDir } | Out-Null } catch { $badCaught = $true }
    $gp = Api-Post '/api/games/set-path' @{ engineId = 'fallout4'; gameDir = $gameDirA }
    $eng = Api-Get '/api/engines'
    $fo4 = $eng.engines | Where-Object { $_.engineId -eq 'fallout4' } | Select-Object -First 1
    Assert-Check 'P3' ($badCaught -and $gp.ok -and $fo4.detected -eq $true -and $fo4.installDir -eq $gameDirA) ("Custom game .exe validation rejected empty folder and persisted FO4_CopyA in /api/engines!")

    # P4: POST /api/profiles/set-game-dir rewrites virtual= game root & Data in existing .stratum profile cleanly
    $sw = Api-Post '/api/profiles/set-game-dir' @{ profileId = 'custom-v120_custom_loc'; gameDir = $gameDirB }
    $stratumTxt = Get-Content "$customProfDir\v120_custom_loc.stratum" -Raw
    Assert-Check 'P4' ($sw.ok -and ($stratumTxt -match [regex]::Escape("virtual=$gameDirB")) -and ($stratumTxt -match [regex]::Escape("virtual=$gameDirB\Data")) -and ($stratumTxt -notmatch 'FO4_CopyA')) ("1-click profile game directory switch rewrote both Game Root and Data virtual= paths cleanly!")

    # P5: POST /api/onboarding/complete persists simple player mode + onboardingDone=true
    $ob = Api-Post '/api/onboarding/complete' @{ language = 'ru'; profilesDir = $customProfDir; casCacheDir = $customCasDir; defaultMode = 'player' }
    Assert-Check 'P5' ($ob.ok -and $ob.settings.onboardingDone -eq $true -and $ob.settings.defaultMode -eq 'player' -and $ob.settings.profilesDir -eq $customProfDir) ("3-step onboarding completion persisted defaultMode=player, custom paths, and onboardingDone=true!")

} finally {
    if ($uiProc -and !$uiProc.HasExited) { Stop-Process -Id $uiProc.Id -Force -ErrorAction SilentlyContinue }
    Cleanup-Sandbox
}

$col = if ($fail -eq 0) { 'Green' } else { 'Red' }
Write-Host ("`n=== STRATUM v1.2.0 ONBOARDING & PATHS E2E SUMMARY: {0} PASS / {1} FAIL ===" -f $pass, $fail) -ForegroundColor $col
if ($fail -ne 0) { exit 1 }
