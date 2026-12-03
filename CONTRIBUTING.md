# Contributing to STRATUM

Thank you for your interest in contributing to **STRATUM** — a clean-room C++20 x64 multi-engine mod management platform and native Virtual File System (`StratumVFS v2`).

## Clean-Room & Licensing Rules (Important)

- **100% Clean-Room Contributions:** Do **not** copy code from Mod Organizer 2 (`USVFS`), Vortex, Wabbajack, Bethesda tools, or any third-party GPL/proprietary project without compatible attribution. Every PR must be original work or cleanly licensed under a GNU AGPLv3-compatible license.
- **License:** All public contributions to this repository are licensed under **GNU AGPLv3** (`LICENSE`).
- **BYOF & Zero-DMCA Policy:** Never commit copyrighted game assets, mod archives, API tokens, personal data, or hardcoded third-party modpack CDN hostnames (`tests/Run-WabbajackTests.ps1` `T7` enforces this automatically).
- **Zero Antivirus Bypass Policy:** Never add code that modifies, disables, or requests exclusions from Windows Defender or other security software (`tests/Run-TurboAndStorageTests.ps1` `T6` enforces this automatically).

## Building Locally (Windows x64)

1. Install **llvm-mingw** (`x86_64-w64-mingw32-clang++`, UCRT) into `tools/llvm-mingw/`.
2. Place the **Microsoft WebView2 SDK** NuGet contents in `tools/webview2/`.
3. Build all binaries from PowerShell:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\build.ps1
   ```

## Running the Automated Test Suites

Before opening a Pull Request, please run the full local verification suite:

```powershell
# 1. Core VFS (T1-T15: CoW, whiteouts, child injection, LdrLoadDll, 8-thread race stress, NT-path fuzzer)
#    + 15 host disk-immutability checks + 300-mod benchmark (B1-B7)
powershell -ExecutionPolicy Bypass -File .\tests\Run-StratumTests.ps1

# 2. Turbo Archive Compiler (BA2/BSA v105) + Win11 Dev Drive detector + live hide_file= VFS + zero-AV-exclusion audit
powershell -ExecutionPolicy Bypass -File .\tests\Run-TurboAndStorageTests.ps1

# 3. Native .wabbajack + Octodiff + CreateBSA + BYOF compliance (T1-T10)
powershell -ExecutionPolicy Bypass -File .\tests\Run-WabbajackTests.ps1

# 4. Zero-Copy MO2 & Vortex Migrator E2E (G1-G5)
powershell -ExecutionPolicy Bypass -File .\tests\Run-MigratorTests.ps1
```

## Ways to Contribute

- **Live Game Testing:** Test STRATUM on any game in `engines/catalog.json` (especially those marked *Adapter & Config Tested* or *Catalog Beta* in `README.md`) and submit a **Live Game Test Report** issue.
- **New Game Definitions:** Add declarative game adapters to `engines/catalog.json` (no C++ rebuild needed for standard data-root games!).
- **UI Localizations:** Improve or add translations in `ui/web/locales/`.
- **Core C++20 VFS & Engine Hardening:** Edge cases in NT path resolution, concurrency tests, new archive formats, or Crash Radar analyzers.
