param([switch]$UiOnly)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$cc = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-clang++.exe'
$outDir = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$commonFlags = @(
    '-std=c++20',
    '-O2',
    '-ffunction-sections',
    '-fdata-sections',
    '-Wl,--gc-sections',
    '-s',
    '-Wall',
    '-Wextra',
    '-static-libgcc',
    '-static-libstdc++',
    '-Wl,-Bstatic',
    '-lwinpthread',
    '-Wl,-Bdynamic'
)

function Unlock-BuildBinary([string]$binPath) {
    $prevPath = "$binPath.prev"
    if (Test-Path $prevPath) { Remove-Item $prevPath -Force -ErrorAction SilentlyContinue }
    if (Test-Path $binPath) {
        try { [System.IO.File]::OpenWrite($binPath).Close() }
        catch { Move-Item -Path $binPath -Destination $prevPath -Force }
    }
}

if (-not $UiOnly) {
Write-Host '=== Building StratumVFS_x64.dll ==='
Unlock-BuildBinary "$outDir\StratumVFS_x64.dll"
& $cc -shared @commonFlags "-I$root\core\vfs" `
    "$root\core\vfs\x64_detour.cpp" `
    "$root\core\vfs\vfs_core.cpp" `
    -o "$outDir\StratumVFS_x64.dll" `
    -lkernel32 -lntdll
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== Building StratumRun.exe ==='
Unlock-BuildBinary "$outDir\StratumRun.exe"
& $cc -municode @commonFlags "-I$root\core\vfs" `
    "$root\core\host\stratum_run.cpp" `
    -o "$outDir\StratumRun.exe" `
    -lkernel32 -luser32
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== Building StratumPack.exe ==='
Unlock-BuildBinary "$outDir\StratumPack.exe"
& $cc -municode @commonFlags "-I$root\core\pack" `
    "$root\core\pack\pack_crypto.cpp" `
    "$root\core\pack\pack_json.cpp" `
    "$root\core\pack\stratum_pack.cpp" `
    -o "$outDir\StratumPack.exe" `
    -lkernel32 -lbcrypt -lcabinet
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host '=== Building StratumUI.exe (Native Win32 + Edge WebView2) ==='
$windres = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-windres.exe'
& $windres "-I$root\ui\src" "$root\ui\src\stratum_ui.rc" -O coff -o "$outDir\stratum_ui.res"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$uiExe = "$outDir\StratumUI.exe"
$uiPrev = "$outDir\StratumUI.prev.exe"
if (Test-Path $uiPrev) { Remove-Item $uiPrev -Force -ErrorAction SilentlyContinue }
if (Test-Path $uiExe) {
    try { [System.IO.File]::OpenWrite($uiExe).Close() }
    catch { Move-Item -Path $uiExe -Destination $uiPrev -Force }
}
& $cc -municode -mwindows @commonFlags `
    "-I$root\core\pack" `
    "-I$root\core\crash" `
    "-I$root\core\engines" `
    "-I$root\core\config" `
    "-I$root\core\nexus" `
    "-I$root\core\system" `
    "-I$root\ui\src" `
    '-isystem' "$root\tools\webview2\build\native\include" `
    "$root\core\pack\pack_crypto.cpp" `
    "$root\core\pack\pack_json.cpp" `
    "$root\core\pack\stratum_list.cpp" `
    "$root\core\crash\crash_radar.cpp" `
    "$root\core\engines\engine_adapter.cpp" `
    "$root\core\engines\runtime_guard.cpp" `
    "$root\core\engines\engine_doctor.cpp" `
    "$root\core\engines\turbo_archive.cpp" `
    "$root\core\engines\conflict_patcher.cpp" `
    "$root\core\engines\tool_hub.cpp" `
    "$root\core\engines\body_studio.cpp" `
    "$root\core\engines\smart_sorter.cpp" `
    "$root\core\engines\migrator.cpp" `
    "$root\core\config\config_overlay.cpp" `
    "$root\core\config\tweak_studio.cpp" `
    "$root\core\nexus\nexus_client.cpp" `
    "$root\core\nexus\collection_autopilot.cpp" `
    "$root\core\nexus\wabbajack_importer.cpp" `
    "$root\core\nexus\translation_engine.cpp" `
    "$root\core\nexus\string_forwarder.cpp" `
    "$root\core\system\hw_monitor.cpp" `
    "$root\core\system\storage_perf.cpp" `
    "$root\ui\src\ui_backend.cpp" `
    "$root\ui\src\download_browser.cpp" `
    "$root\ui\src\stratum_ui.cpp" `
    "$outDir\stratum_ui.res" `
    -o "$outDir\StratumUI.exe" `
    -lkernel32 -luser32 -lgdi32 -lshell32 -lole32 -luuid -ldwmapi -lws2_32 -lpsapi -lbcrypt -lcabinet -lversion -lwinhttp -lwindowscodecs -ldxgi -lpdh
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if (!(Test-Path "$outDir\WebView2Loader.dll")) {
    Copy-Item -Force "$root\tools\webview2\build\native\x64\WebView2Loader.dll" "$outDir\WebView2Loader.dll"
} else {
    try { Copy-Item -Force "$root\tools\webview2\build\native\x64\WebView2Loader.dll" "$outDir\WebView2Loader.dll" -ErrorAction Stop } catch { }
}

if (-not $UiOnly) {
Write-Host '=== Building StratumTests.exe ==='
& $cc -municode @commonFlags `
    "-I$root\core\vfs" `
    "$root\core\vfs\x64_detour.cpp" `
    "$root\tests\stratum_tests.cpp" `
    -o "$outDir\StratumTests.exe" `
    -lkernel32
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== Building VirtualPluginProbe.dll ==='
& $cc -shared @commonFlags `
    "$root\tests\virtual_plugin_probe.cpp" `
    -o "$outDir\VirtualPluginProbe.dll" `
    -lkernel32
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '=== Building Fo4ChildProbe.exe (with 1.10.163.0 version resource) ==='
$windres = Join-Path $root 'tools\llvm-mingw\bin\x86_64-w64-mingw32-windres.exe'
& $windres "$root\tests\fo4_child_probe.rc" -O coff -o "$outDir\fo4_child_probe.res"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $cc -municode @commonFlags `
    "$root\tests\fo4_child_probe.cpp" `
    "$outDir\fo4_child_probe.res" `
    -o "$outDir\Fo4ChildProbe.exe" `
    -lkernel32
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host '=== Build Artifacts ==='
Get-ChildItem $outDir | Select-Object Name, Length, LastWriteTime
