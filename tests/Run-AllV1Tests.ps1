$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$suites = @(
    'D:\StratumWorkspace\tests\Run-AntiRule11Tests.ps1',
    'D:\StratumWorkspace\tests\Run-CrashRadarTests.ps1',
    'D:\StratumWorkspace\tests\Run-MultiEngineTests.ps1',
    'D:\StratumWorkspace\tests\Run-ConfigShareFomodTests.ps1',
    'D:\StratumWorkspace\tests\Run-MigratorTests.ps1',
    'D:\StratumWorkspace\tests\Run-NexusCollectionsTests.ps1',
    'D:\StratumWorkspace\tests\Run-AutopilotDisplayTests.ps1',
    'D:\StratumWorkspace\tests\Run-TranslationTests.ps1'
)

Write-Host '================================================================' -ForegroundColor Cyan
Write-Host '  STRATUM v1.0.0 — FULL E2E VERIFICATION SUITE (ALL 8 SUITES)'    -ForegroundColor Cyan
Write-Host '================================================================' -ForegroundColor Cyan

foreach ($s in $suites) {
    Write-Host "`n>>> Running $(Split-Path -Leaf $s) ..." -ForegroundColor Yellow
    & powershell -NoProfile -ExecutionPolicy Bypass -File $s
    if ($LASTEXITCODE -ne 0) {
        Write-Host "FAILED SUITE: $s (exit $LASTEXITCODE)" -ForegroundColor Red
        exit $LASTEXITCODE
    }
}

Write-Host "`n================================================================" -ForegroundColor Green
Write-Host '  ALL 8 STRATUM v1.0.0 E2E SUITES PASSED (0 FAILURES!)'           -ForegroundColor Green
Write-Host '================================================================' -ForegroundColor Green
