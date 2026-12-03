# STRATUM Code Signing Policy

## Purpose
This policy governs how official Windows x64 binaries of **STRATUM** (`https://github.com/Stratum-Core-Dev/stratum`) are built, verified, and digitally signed to protect users from tampering and establish publisher trust in Windows SmartScreen.

## Scope of Signed Artifacts
Only the following reproducible x64 binaries built directly from tagged commits in the public `Stratum-Core-Dev/stratum` repository are eligible for code signing:
- `StratumUI.exe` — Native Win32 + WebView2 management interface
- `StratumRun.exe` — VFS profile host & SHM v2 index builder
- `StratumVFS_x64.dll` — User-mode NT-syscall VFS overlay engine
- `StratumPack.exe` — Cryptographic manifest & pack CLI

## Build Integrity & Security Commitments
- **100% Open-Source Clean-Room Code:** All signed binaries are compiled strictly from the public GNU AGPLv3 repository via GitHub Actions (`.github/workflows/ci-build.yml`). Local developer builds are never submitted for release signing.
- **Automated Verification:** Every build must pass the full VFS correctness, disk-immutability, and Wabbajack/BYOF compliance test suites before artifact packaging.
- **No Antivirus Bypass or Tampering:** STRATUM never disables, bypasses, or requests exclusions from Windows Defender or third-party antivirus software. Performance optimizations strictly use standard game archive formats (`.ba2`/`.bsa`) and Microsoft-documented Windows 11 Dev Drive (ReFS) APIs.
- **Zero Telemetry & Zero Hidden Network Calls:** STRATUM contains no analytics, ads, trackers, or unauthorized background network activity.

## Roles & Approval Process
- **Committers & Reviewers:** Project maintainers listed in `Stratum-Core-Dev/stratum` with write access.
- **Release Approvers:** Repository administrators with 2FA enabled who review release tags, changelogs, and CI build outputs before approving a signing request.

## Code Signing Attribution
Once approved under the SignPath Open Source program, official releases will be signed with:
> Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).
