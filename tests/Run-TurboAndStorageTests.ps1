$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$cc = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-clang++.exe'
$outExe = Join-Path $root 'build\TurboStorageTests.exe'

Write-Host '=== Compiling TurboStorageTests.exe ==='
& $cc -municode -std=c++20 -O2 -Wall -Wextra -static-libgcc -static-libstdc++ '-Wl,-Bstatic' -lwinpthread '-Wl,-Bdynamic' `
    "-I$root\core\pack" "-I$root\core\engines" "-I$root\core\nexus" "-I$root\core\system" `
    "$root\core\pack\pack_crypto.cpp" `
    "$root\core\pack\pack_json.cpp" `
    "$root\core\engines\engine_doctor.cpp" `
    "$root\core\engines\turbo_archive.cpp" `
    "$root\core\system\storage_perf.cpp" `
    "$root\tests\turbo_storage_tests.cpp" `
    -o $outExe -lkernel32 -lbcrypt -lcabinet
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== Running T1-T4 (Hashes, FO4 BA2, Skyrim SE BSA v105, Win11 Dev Drive) ==='
& $outExe "$root\tests\turbo_sandbox"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== Running T5 (Live StratumRun + StratumVFS hide_file= Zero-Copy SHM E2E) ==='
$sb = Join-Path $root 'tests\turbo_vfs_e2e'
if (Test-Path $sb) { Remove-Item -Recurse -Force $sb }
$gameData = Join-Path $sb 'game\Data'
$modDir   = Join-Path $sb 'mods\ModA'
$turboDir = Join-Path $sb 'mods_patches\_StratumTurboPack'
$owDir    = Join-Path $sb 'overwrite\Data'
New-Item -ItemType Directory -Force -Path "$gameData\meshes", "$modDir\meshes\weapons", "$modDir\F4SE\Plugins", $turboDir, $owDir | Out-Null

Set-Content -Path "$modDir\meshes\weapons\packed_rifle.nif" -Value 'LOOSE_PACKED_MUST_BE_HIDDEN' -NoNewline
Set-Content -Path "$modDir\F4SE\Plugins\stay_loose.ini"     -Value 'STAY_VISIBLE=1' -NoNewline
Set-Content -Path "$turboDir\StratumTurbo_01 - Main.ba2"    -Value 'BTDX_DUMMY' -NoNewline
$whFile = Join-Path $turboDir 'turbo_whiteouts.txt'
Set-Content -Path $whFile -Value "# test whiteouts`r`nmeshes\weapons\packed_rifle.nif`r`n"

$profPath = Join-Path $sb 'e2e.stratum'
Set-Content -Path $profPath -Value @"
[root]
virtual=$gameData
overwrite=$owDir
isolate=0
layer=$turboDir
hide_file=$whFile
layer=$modDir
"@

$probeScript = @"
`$hiddenExists = Test-Path '$gameData\meshes\weapons\packed_rifle.nif'
`$iniExists    = Test-Path '$gameData\F4SE\Plugins\stay_loose.ini'
`$ba2Exists    = Test-Path '$gameData\StratumTurbo_01 - Main.ba2'
Write-Output "PROBE hiddenExists=`$hiddenExists iniExists=`$iniExists ba2Exists=`$ba2Exists"
"@
$probePs1 = Join-Path $sb 'probe.ps1'
Set-Content -Path $probePs1 -Value $probeScript

$psExe = "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe"
$vfsDll = Join-Path $root 'build\StratumVFS_x64.dll'
$out = & "$root\build\StratumRun.exe" --wait-tree $profPath $vfsDll $psExe -NoProfile -ExecutionPolicy Bypass -File $probePs1 2>&1 | Out-String
Write-Host $out.Trim()
if ($out -notmatch 'PROBE hiddenExists=False iniExists=True ba2Exists=True') {
    Write-Host '[FAIL] T5 Live VFS hide_file= verification failed!'
    exit 1
}
Write-Host '[PASS] T5 Live StratumVFS hide_file= hides packed loose assets while keeping BA2 & F4SE INI visible'

Write-Host '=== Running T6 (Zero-AV-Exclusion Security Compliance Check) ==='
$checkedFiles = @(
    "$root\core\system\storage_perf.cpp",
    "$root\core\engines\turbo_archive.cpp",
    "$root\ui\src\ui_backend.cpp",
    "$root\ui\web\app.js"
)
$badHits = Select-String -Path $checkedFiles -Pattern 'Add-MpPreference|ExclusionPath|windowsdefender://' -CaseSensitive:$false
if ($badHits) {
    Write-Host '[FAIL] T6 Forbidden AV-exclusion code detected!'
    $badHits | Format-Table Path, LineNumber, Line
    exit 1
}
Write-Host '[PASS] T6 Zero antivirus exclusion commands or Defender bypass strings present'

Remove-Item -Recurse -Force $sb -ErrorAction SilentlyContinue
Write-Host 'ALL TURBO + STORAGE + SECURITY TESTS PASSED!'
