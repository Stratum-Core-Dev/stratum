$ErrorActionPreference = 'Stop'
$root = 'D:\StratumWorkspace'
$pack = Join-Path $root 'build\StratumPack.exe'
$run  = Join-Path $root 'build\StratumRun.exe'
$dll  = Join-Path $root 'build\StratumVFS_x64.dll'

$sb = Join-Path $root 'tests\pack_sandbox'
if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }

$utf8NoBom = [System.Text.UTF8Encoding]::new($false)
function Write-Exact([string]$rel, [string]$content) {
    $full = Join-Path $sb $rel
    $dir = Split-Path -Parent $full
    if (!(Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [System.IO.File]::WriteAllText($full, $content, $utf8NoBom)
}
function Write-Bytes([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $sb $rel
    $dir = Split-Path -Parent $full
    if (!(Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [System.IO.File]::WriteAllBytes($full, $bytes)
}

$pass = 0; $fail = 0
function Assert-Pack([bool]$cond, [string]$msg) {
    if ($cond) { $script:pass++; Write-Host "[PACK PASS] $msg" }
    else       { $script:fail++; Write-Host "[PACK FAIL] $msg" }
}

# --- Build realistic test game & 3 mods (v1.0) ---
Write-Exact 'Game\Fallout4.exe'  'FALLOUT4_OLDGEN_1_10_163_BINARY_STUB'
Write-Exact 'Game\Data\vanilla.esm' 'VANILLA_ESM'
Write-Exact 'BadGame\Fallout4.exe'  'FALLOUT4_NEXTGEN_WRONG_VERSION'
New-Item -ItemType Directory -Force -Path (Join-Path $sb 'FakeUserDocs\Fallout4') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $sb 'FakeUserApp\Fallout4') | Out-Null

# Highly compressible 200 KB script/JSON text
$bigScript = ("// STRATUM Papyrus Script Line 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ`n" * 3000)
# Identical 64 KB binary duplicated across all 3 mods (to prove CAS dedup!)
$rng = [System.Random]::new(42)
$dupBytes = New-Object byte[] 65536
$rng.NextBytes($dupBytes)
# Simulated .ba2 raw incompressible blob (32 KB random)
$ba2Bytes = New-Object byte[] 32768
$rng.NextBytes($ba2Bytes)

Write-Exact 'SrcModsV1\ModAlpha\shared.txt'         'WINNER_ALPHA_V1'
Write-Exact 'SrcModsV1\ModAlpha\ModAlpha.esp'       'ALPHA_ESP'
Write-Exact 'SrcModsV1\ModAlpha\Scripts\Huge.psc'   $bigScript
Write-Bytes 'SrcModsV1\ModAlpha\dup_texture.dds'    $dupBytes

Write-Exact 'SrcModsV1\ModBeta\shared.txt'          'LOSER_BETA_V1'
Write-Exact 'SrcModsV1\ModBeta\beta_only.txt'       'BETA_V1_DATA'
Write-Bytes 'SrcModsV1\ModBeta\dup_texture.dds'     $dupBytes
Write-Bytes 'SrcModsV1\ModBeta\ModBeta - Main.ba2'  $ba2Bytes

Write-Exact 'SrcModsV1\ModGamma\obsolete_v1.txt'    'WILL_BE_REMOVED_IN_V2'
Write-Bytes 'SrcModsV1\ModGamma\dup_texture.dds'    $dupBytes
Write-Exact ("SrcModsV1\ModGamma\Sound\$([char]0x041E)$([char]0x0437)$([char]0x0432)$([char]0x0443)$([char]0x0447)$([char]0x043A)$([char]0x0430)_01.fuz") 'CYR_FUZ_V1'

Write-Exact 'SrcProfileV1\modlist.txt'        "+ModAlpha`n+ModBeta`n+ModGamma`n"
Write-Exact 'SrcProfileV1\plugins.txt'        "*ModAlpha.esp`n"
Write-Exact 'SrcProfileV1\Fallout4Custom.ini' "[Archive]`nbInvalidateOlderFiles=1`n"

Write-Host '=== P1: StratumPack compile v1.0 (CAS dedup + Windows Compression API) ==='
& $pack compile --name 'Stratum Test Pack' --version '1.0.0' `
    --game "$sb\Game" --mods "$sb\SrcModsV1" --profile "$sb\SrcProfileV1" --out "$sb\RepoV1"
Assert-Pack ($LASTEXITCODE -eq 0) 'P1a: compile v1.0 succeeded'

$m1 = Get-Content "$sb\RepoV1\manifest.spack.json" -Raw | ConvertFrom-Json
Assert-Pack ($m1.stats.modCount -eq 3 -and $m1.stats.totalFiles -eq 13) "P1b: manifest tracked 3 mods & 13 total files (mods=$($m1.stats.modCount), files=$($m1.stats.totalFiles))"
Assert-Pack ($m1.stats.dedupSavedBytes -ge 131072) "P1c: CAS deduplicated identical 64KB blob across 3 mods (saved=$($m1.stats.dedupSavedBytes) B)"
Assert-Pack ($m1.stats.storedTotalBytes -lt ($m1.stats.uniqueRawBytes / 2)) "P1d: XPRESS_HUFF compressed compressible assets strongly (unique=$($m1.stats.uniqueRawBytes) B -> stored=$($m1.stats.storedTotalBytes) B)"

Write-Host ''
Write-Host '=== P2: StratumPack install (wrong-game guard + NTFS hardlink + .stratum autogen) ==='
$ErrorActionPreference = 'Continue'
& $pack install --repo "$sb\RepoV1" --game "$sb\BadGame" --target "$sb\BadTarget" --hardlink 2>&1 | Out-Null
$badGameRc = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
Assert-Pack ($badGameRc -ne 0) 'P2a: install REJECTS mismatched game executable SHA-256 (NextGen guard!)'

& $pack install --repo "$sb\RepoV1" --game "$sb\Game" --target "$sb\TargetInstall" --hardlink `
    --docs-root "$sb\FakeUserDocs\Fallout4" --appdata-root "$sb\FakeUserApp\Fallout4"
Assert-Pack ($LASTEXITCODE -eq 0) 'P2b: install v1.0 succeeded with --hardlink'
Assert-Pack (Test-Path "$sb\TargetInstall\stratum-test-pack.stratum") 'P2c: auto-generated stratum-test-pack.stratum profile'

Write-Host ''
Write-Host '=== P3: End-to-End STRATUM Pipeline (StratumPack -> StratumRun -> StratumVFS!) ==='
$psExe = "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"
$e2eScript = @"
`$shared  = [System.IO.File]::ReadAllText('$sb\Game\Data\shared.txt')
`$beta    = [System.IO.File]::ReadAllText('$sb\Game\Data\beta_only.txt')
`$plugins = [System.IO.File]::ReadAllText('$sb\FakeUserApp\Fallout4\plugins.txt')
`$ini     = [System.IO.File]::ReadAllText('$sb\FakeUserDocs\Fallout4\Fallout4Custom.ini')
[System.IO.File]::WriteAllText('$sb\FakeUserDocs\Fallout4\Saves\PlayerSave_KeepMe.fos', 'PRECIOUS_PLAYER_SAVE')
if (`$shared -eq 'WINNER_ALPHA_V1' -and `$beta -eq 'BETA_V1_DATA' -and `$plugins -match 'ModAlpha\.esp' -and `$ini -match 'bInvalidateOlderFiles=1') {
    Write-Host 'E2E_VFS_OK'
    exit 0
}
exit 1
"@
$e2ePath = "$sb\e2e_v1.ps1"
[System.IO.File]::WriteAllText($e2ePath, $e2eScript, $utf8NoBom)
$e2eOut = & $run --quiet "$sb\TargetInstall\stratum-test-pack.stratum" $dll $psExe -NoProfile -ExecutionPolicy Bypass -File $e2ePath
Assert-Pack ($LASTEXITCODE -eq 0 -and ($e2eOut -join "`n") -match 'E2E_VFS_OK') 'P3a: StratumRun + StratumVFS booted directly from StratumPack-generated .stratum profile!'
Assert-Pack ((Test-Path "$sb\TargetInstall\profile\Documents\Saves\PlayerSave_KeepMe.fos") -and !(Test-Path "$sb\FakeUserDocs\Fallout4\Saves\PlayerSave_KeepMe.fos")) 'P3b: Player save routed cleanly to installed Stratum profile'

Write-Host ''
Write-Host '=== P4: StratumPack verify + tamper detection + --repair self-healing ==='
& $pack verify --target "$sb\TargetInstall" --game "$sb\Game"
Assert-Pack ($LASTEXITCODE -eq 0) 'P4a: clean verify passed (0 missing, 0 corrupted)'

# Deliberately replace 1 installed file with corrupted bytes (unlink first so NTFS hardlink doesn't mutate local CAS repo!) & delete 1 file!
Remove-Item "$sb\TargetInstall\mods\ModAlpha\shared.txt" -Force
[System.IO.File]::WriteAllText("$sb\TargetInstall\mods\ModAlpha\shared.txt", 'CORRUPTED_BYTES', $utf8NoBom)
Remove-Item "$sb\TargetInstall\mods\ModBeta\beta_only.txt" -Force

$ErrorActionPreference = 'Continue'
& $pack verify --target "$sb\TargetInstall" --game "$sb\Game"
$badVerifyRc = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
Assert-Pack ($badVerifyRc -ne 0) 'P4b: verify caught corrupted & missing files'

& $pack verify --target "$sb\TargetInstall" --game "$sb\Game" --repair --repo "$sb\RepoV1" --hardlink
Assert-Pack ($LASTEXITCODE -eq 0) 'P4c: verify --repair self-healed both files from CAS'

& $pack verify --target "$sb\TargetInstall" --game "$sb\Game"
Assert-Pack ($LASTEXITCODE -eq 0 -and ([System.IO.File]::ReadAllText("$sb\TargetInstall\mods\ModAlpha\shared.txt") -eq 'WINNER_ALPHA_V1')) 'P4d: post-repair verify 100% green and bytes restored'

Write-Host ''
Write-Host '=== P5: StratumPack compile v2.0 + diff (v1->v2) + apply-delta ==='
Copy-Item -Recurse -Force "$sb\SrcModsV1" "$sb\SrcModsV2"
Copy-Item -Recurse -Force "$sb\SrcProfileV1" "$sb\SrcProfileV2"
# Update 1 file in ModBeta, delete obsolete_v1.txt in ModGamma, add new ModDelta!
Write-Exact 'SrcModsV2\ModBeta\beta_only.txt' 'BETA_V2_UPDATED_CONTENT'
Remove-Item "$sb\SrcModsV2\ModGamma\obsolete_v1.txt" -Force
Write-Exact 'SrcModsV2\ModDelta\NewFeature.esp' 'DELTA_NEW_ESP'
Write-Exact 'SrcProfileV2\modlist.txt' "+ModDelta`n+ModAlpha`n+ModBeta`n+ModGamma`n"
Write-Exact 'SrcProfileV2\plugins.txt' "*ModAlpha.esp`n*NewFeature.esp`n"

& $pack compile --name 'Stratum Test Pack' --version '2.0.0' `
    --game "$sb\Game" --mods "$sb\SrcModsV2" --profile "$sb\SrcProfileV2" --out "$sb\RepoV2"
Assert-Pack ($LASTEXITCODE -eq 0) 'P5a: compile v2.0 succeeded'

& $pack diff --from "$sb\RepoV1\manifest.spack.json" --to "$sb\RepoV2\manifest.spack.json" `
    --to-repo "$sb\RepoV2" --out "$sb\Delta_1_to_2"
Assert-Pack ($LASTEXITCODE -eq 0) 'P5b: diff v1.0 -> v2.0 built delta package'
$dJson = Get-Content "$sb\Delta_1_to_2\delta.sdelta.json" -Raw | ConvertFrom-Json
Assert-Pack ($dJson.newBlobCount -eq 3 -and $dJson.deltaStoredBytes -lt 2048) "P5c: delta contains ONLY 3 tiny changed blobs ($($dJson.deltaStoredBytes) B vs full $($dJson.fullStoredBytes) B!)"

& $pack apply-delta --delta "$sb\Delta_1_to_2" --target "$sb\TargetInstall" --game "$sb\Game" --hardlink `
    --docs-root "$sb\FakeUserDocs\Fallout4" --appdata-root "$sb\FakeUserApp\Fallout4"
Assert-Pack ($LASTEXITCODE -eq 0) 'P5d: apply-delta upgraded v1.0 -> v2.0 cleanly'

& $pack verify --target "$sb\TargetInstall" --manifest "$sb\RepoV2\manifest.spack.json" --game "$sb\Game"
Assert-Pack ($LASTEXITCODE -eq 0) 'P5e: post-delta install passes 100% SHA-256 verification against v2.0 manifest'
Assert-Pack (!(Test-Path "$sb\TargetInstall\mods\ModGamma\obsolete_v1.txt")) 'P5f: removed v1 file pruned cleanly'
Assert-Pack ((Test-Path "$sb\TargetInstall\profile\Documents\Saves\PlayerSave_KeepMe.fos") -and ([System.IO.File]::ReadAllText("$sb\TargetInstall\profile\Documents\Saves\PlayerSave_KeepMe.fos") -eq 'PRECIOUS_PLAYER_SAVE')) 'P5g: player save 100% PRESERVED across v1->v2 delta upgrade!'

# Verify v2 live through StratumRun + StratumVFS!
$e2e2 = @"
`$b = [System.IO.File]::ReadAllText('$sb\Game\Data\beta_only.txt')
`$n = [System.IO.File]::ReadAllText('$sb\Game\Data\NewFeature.esp')
`$p = [System.IO.File]::ReadAllText('$sb\FakeUserApp\Fallout4\plugins.txt')
if (`$b -eq 'BETA_V2_UPDATED_CONTENT' -and `$n -eq 'DELTA_NEW_ESP' -and `$p -match 'NewFeature\.esp') {
    Write-Host 'E2E_V2_OK'
    exit 0
}
exit 1
"@
$e2e2Path = "$sb\e2e_v2.ps1"
[System.IO.File]::WriteAllText($e2e2Path, $e2e2, $utf8NoBom)
$e2e2Out = & $run --quiet "$sb\TargetInstall\stratum-test-pack.stratum" $dll $psExe -NoProfile -ExecutionPolicy Bypass -File $e2e2Path
Assert-Pack ($LASTEXITCODE -eq 0 -and ($e2e2Out -join "`n") -match 'E2E_V2_OK') 'P5h: StratumRun + StratumVFS runs upgraded v2.0 profile with NewFeature.esp live!'

Write-Host ''
Write-Host "=== STRATUM PACK E2E TEST SUMMARY: PASS=$pass FAIL=$fail ==="
if ($fail -ne 0) { exit 1 }
exit 0
