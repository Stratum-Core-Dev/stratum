$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$sb = Join-Path $root 'tests\sandbox'

if (Test-Path $sb) { cmd /c rmdir /s /q "\\?\$sb" 2>$null }
if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }

$utf8NoBom = [System.Text.UTF8Encoding]::new($false)
function Write-Exact([string]$base, [string]$rel, [string]$content) {
    $full = Join-Path $base $rel
    $dir = Split-Path -Parent $full
    if (!(Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [System.IO.File]::WriteAllText($full, $content, $utf8NoBom)
}

# Real game base (must remain 100% immutable!)
Write-Exact $sb 'RealGame\Fallout4.exe.stub'   'REAL_GAME_EXE'
Write-Exact $sb 'RealGame\Data\vanilla.txt'    'VANILLA_BASE'
Write-Exact $sb 'RealGame\Data\shared.txt'     'VANILLA_SHARED'

# Root-level virtual layer (simulates virtual F4SE/ENB/Buffout4 in game root!)
Write-Exact $sb 'Mods\RootLayer\virtual_root_dll.txt' 'VIRTUAL_F4SE_ROOT'

# Mod1 (lower priority)
Write-Exact $sb 'Mods\Mod1\mod1_only.txt'                  'FROM_MOD1'
Write-Exact $sb 'Mods\Mod1\shared.txt'                     'FROM_MOD1_LOW'
Write-Exact $sb 'Mods\Mod1\Mod1.esp'                       'ESP1'
Write-Exact $sb 'Mods\Mod1\Sound\Voice\Valkyrie\0001.fuz'  'MOD1_OLD_FUZ'
Write-Exact $sb 'Mods\Mod1\Sound\Voice\Valkyrie\0002.fuz'  'MOD1_0002_FUZ'

# Mod2 (higher priority)
Write-Exact $sb 'Mods\Mod2\shared.txt'                     'FROM_MOD2_HIGH'
Write-Exact $sb 'Mods\Mod2\Mod2.esp'                       'ESP2'
Write-Exact $sb 'Mods\Mod2\Sound\Voice\Valkyrie\0001.fuz'  'MOD2_LIP_SYNC_FUZ'
$f4seVirtDir = Join-Path $sb 'Mods\Mod2\F4SE\Plugins'
New-Item -ItemType Directory -Force -Path $f4seVirtDir | Out-Null
Copy-Item -Force (Join-Path $root 'build\VirtualPluginProbe.dll') (Join-Path $f4seVirtDir 'VirtualPluginProbe.dll')

# Real user Documents & AppData (foreign files that MUST be hidden!)
Write-Exact $sb 'RealUserDocs\Fallout4\Saves\ForeignRealSave.fos' 'FOREIGN_DO_NOT_SEE'
Write-Exact $sb 'RealUserDocs\Fallout4\Fallout4Custom.ini'        "[General]`nsLanguage=en`n"
Write-Exact $sb 'RealUserAppData\Fallout4\plugins.txt'            "*ForeignPlugin.esp`n"

# Profile writable Overwrite + Isolated Documents + Isolated AppData
New-Item -ItemType Directory -Force -Path (Join-Path $sb 'Profile\OverwriteRoot') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $sb 'Profile\OverwriteData') | Out-Null
Write-Exact $sb 'Profile\Documents\Saves\ProfileSave01.fos' 'PROFILE_SAVE_DATA'
Write-Exact $sb 'Profile\Documents\Fallout4Custom.ini'      "[Pipboy]`nbPipboyDisableFX=1`n"
Write-Exact $sb 'Profile\AppData\plugins.txt'               "*Mod1.esp`n*Mod2.esp`n"

# Intentionally list shorter RealGame BEFORE RealGame\Data to prove longest-prefix root sorting!
$profilePath = Join-Path $sb 'test_v2.stratum'
$profileContent = @"
# STRATUM Milestone 2 Integration Test Profile
[root]
virtual=$sb\RealGame
overwrite=$sb\Profile\OverwriteRoot
isolate=0
layer=$sb\Mods\RootLayer

[root]
virtual=$sb\RealGame\Data
overwrite=$sb\Profile\OverwriteData
isolate=0
layer=$sb\Mods\Mod2
layer=$sb\Mods\Mod1

[root]
virtual=$sb\RealUserDocs\Fallout4
overwrite=$sb\Profile\Documents
isolate=1

[root]
virtual=$sb\RealUserAppData\Fallout4
overwrite=$sb\Profile\AppData
isolate=1
"@
[System.IO.File]::WriteAllText($profilePath, $profileContent, $utf8NoBom)

$stratumRun   = Join-Path $root 'build\StratumRun.exe'
$stratumDll   = Join-Path $root 'build\StratumVFS_x64.dll'
$stratumTests = Join-Path $root 'build\StratumTests.exe'

Write-Host '=== PART 1: StratumVFS v2 Integration, Concurrency & Path-Fuzz Suite (T1-T15, --wait-tree) ==='
& $stratumRun --wait-tree $profilePath $stratumDll $stratumTests $sb
$testExit = $LASTEXITCODE
Write-Host "StratumTests exit code: $testExit"

Write-Host ''
Write-Host '=== PART 2: Host-Side On-Disk Immutability Verification ==='
$diskFail = 0
function Assert-Disk([bool]$cond, [string]$msg) {
    if ($cond) { Write-Host "[DISK PASS] $msg" }
    else { Write-Host "[DISK FAIL] $msg"; $script:diskFail++ }
}

Assert-Disk (!(Test-Path (Join-Path $sb 'RealGame\Data\new_runtime_mcm.json'))) 'RealGame\Data has NO runtime-created file'
Assert-Disk (!(Test-Path (Join-Path $sb 'RealGame\Data\mod1_only.txt'))) 'RealGame\Data has NO CoW mod1_only.txt'
Assert-Disk (!(Test-Path (Join-Path $sb 'RealGame\Data\F4SE_NewCache'))) 'RealGame\Data has NO CreateDirectoryW leak'
Assert-Disk (!(Test-Path (Join-Path $sb 'RealGame\Data\RaceStress'))) 'RealGame\Data has NO T14 concurrency stress leak'
Assert-Disk ((Get-ChildItem (Join-Path $sb 'RealGame\Data') -Filter 'lp0_*' -ErrorAction SilentlyContinue).Count -eq 0) 'RealGame\Data has NO T15b >300-char long-path leak'
Assert-Disk (([System.IO.File]::ReadAllText((Join-Path $sb 'RealGame\Data\shared.txt'))) -eq 'VANILLA_SHARED') 'RealGame\Data\shared.txt untouched'
Assert-Disk (([System.IO.File]::ReadAllText((Join-Path $sb 'Mods\Mod1\mod1_only.txt'))) -eq 'FROM_MOD1') 'Mods\Mod1\mod1_only.txt 100% immutable'
Assert-Disk (([System.IO.File]::ReadAllText((Join-Path $sb 'Mods\Mod1\Mod1.esp'))) -eq 'ESP1') 'Mods\Mod1\Mod1.esp STILL intact after virtual rename'
Assert-Disk (([System.IO.File]::ReadAllText((Join-Path $sb 'Mods\Mod2\Mod2.esp'))) -eq 'ESP2') 'Mods\Mod2\Mod2.esp STILL intact after virtual delete+recreate'
Assert-Disk (Test-Path (Join-Path $sb 'Profile\OverwriteData\Mod1_Renamed.esp')) 'Profile\OverwriteData\Mod1_Renamed.esp created by CoW rename'
Assert-Disk (Test-Path (Join-Path $sb 'Profile\OverwriteData\F4SE_NewCache')) 'Profile\OverwriteData\F4SE_NewCache created by CreateDirectoryW'
Assert-Disk (!(Test-Path (Join-Path $sb 'RealUserDocs\Fallout4\Saves\NewAutoSave.fos'))) 'RealUserDocs has NO NewAutoSave leak'
Assert-Disk (!(Test-Path (Join-Path $sb 'RealUserDocs\Fallout4\Saves\AtomicSave.fos'))) 'RealUserDocs has NO AtomicSave rename leak'
Assert-Disk ((Test-Path (Join-Path $sb 'Profile\Documents\Saves\AtomicSave.fos')) -and ([System.IO.File]::ReadAllText((Join-Path $sb 'Profile\Documents\Saves\AtomicSave.fos')) -eq 'ATOMIC_FO4_SAVE_V2')) 'Profile\Documents\Saves\AtomicSave.fos holds atomic renamed save'
Assert-Disk (Test-Path (Join-Path $sb "Profile\Documents\Saves\$([char]0x041F)$([char]0x0440)$([char]0x043E)$([char]0x0444)$([char]0x0438)$([char]0x043B)$([char]0x044C)_01.fos")) 'Profile\Documents\Saves holds Unicode Cyrillic save'

Write-Host ''
Write-Host '=== PART 3: 300-Mod / 6,000-File Stress & Speed Benchmark ==='
$bench = Join-Path $root 'tests\bench300'
if (Test-Path $bench) { Remove-Item -Recurse -Force $bench }
New-Item -ItemType Directory -Force -Path (Join-Path $bench 'RealGame\Data') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $bench 'Profile\Overwrite') | Out-Null

$swGen = [System.Diagnostics.Stopwatch]::StartNew()
$layers = New-Object System.Collections.Generic.List[string]
for ($m = 1; $m -le 300; $m++) {
    $mTag = $m.ToString('D3')
    $mDir = Join-Path $bench "Mods\Mod_$mTag"
    $meshDir = Join-Path $mDir 'Meshes'
    $texDir  = Join-Path $mDir 'Textures'
    New-Item -ItemType Directory -Force -Path $meshDir | Out-Null
    New-Item -ItemType Directory -Force -Path $texDir  | Out-Null
    for ($f = 1; $f -le 10; $f++) {
        $fTag = $f.ToString('D2')
        [System.IO.File]::WriteAllText((Join-Path $meshDir "mod_${mTag}_item_${fTag}.nif"), "M$mTag", $utf8NoBom)
        [System.IO.File]::WriteAllText((Join-Path $texDir  "mod_${mTag}_tex_${fTag}.dds"),  "T$mTag", $utf8NoBom)
    }
    if ($m -eq 1 -or $m -eq 150 -or $m -eq 300) {
        [System.IO.File]::WriteAllText((Join-Path $meshDir 'contested_shared.nif'), "WINNER_MOD_$mTag", $utf8NoBom)
    }
    if ($m -in @(10, 75, 140, 220, 295)) {
        $rareDir = Join-Path $mDir 'Sound\Voice\Rare'
        New-Item -ItemType Directory -Force -Path $rareDir | Out-Null
        [System.IO.File]::WriteAllText((Join-Path $rareDir "voice_$mTag.fuz"), "V$mTag", $utf8NoBom)
    }
    $layers.Add($mDir)
}
$swGen.Stop()
Write-Host ("Generated 300 mods (~6,008 files) in {0:N0} ms" -f $swGen.ElapsedMilliseconds)

# Priority order: Mod_300 highest -> Mod_001 lowest
$layers.Reverse()
$benchLines = New-Object System.Collections.Generic.List[string]
$benchLines.Add('[root]')
$benchLines.Add("virtual=$bench\RealGame\Data")
$benchLines.Add("overwrite=$bench\Profile\Overwrite")
$benchLines.Add('isolate=0')
foreach ($l in $layers) { $benchLines.Add("layer=$l") }
$benchProfile = Join-Path $bench 'bench300.stratum'
[System.IO.File]::WriteAllLines($benchProfile, $benchLines, $utf8NoBom)

& $stratumRun --quiet $benchProfile $stratumDll $stratumTests $bench --bench
$benchExit = $LASTEXITCODE
Write-Host "Benchmark exit code: $benchExit"

if ($testExit -ne 0 -or $diskFail -ne 0 -or $benchExit -ne 0) {
    $logFile = "$profilePath.vfs.log"
    if (Test-Path $logFile) {
        Write-Host '=== VFS Log Tail ==='
        Get-Content $logFile | Select-Object -Last 60
    }
    exit 1
}
exit 0
