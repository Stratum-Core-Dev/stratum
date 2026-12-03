# Security Policy

## Supported Versions

STRATUM is currently in active beta development. Security fixes are applied directly to the latest `v1.x-beta` release branch and `main`.

| Version | Supported |
|---|---|
| Latest `v1.2.x-beta` / `main` | ✅ Supported |
| Older beta snapshots | ❌ Upgrade to latest release |

## Security Architecture Commitments

Because `StratumVFS_x64.dll` operates as a user-mode NT-syscall VFS overlay injected into game processes, we enforce strict security invariants across the entire repository:

1. **Zero Antivirus Exclusions or Tampering:** STRATUM never disables, bypasses, or requests exclusions from Windows Defender or any third-party antivirus software. This invariant is enforced automatically in CI (`tests/Run-TurboAndStorageTests.ps1` `T6`).
2. **Zero Network Calls in `StratumVFS_x64.dll`:** The VFS DLL links strictly against `kernel32` and `ntdll` — no WinHTTP, no WinSock, no telemetry.
3. **Immutable Base Game & Host Documents:** All game writes route via Copy-on-Write (`Overwrite` / isolated profile folders). Host Steam directories and real Windows `Documents` remain read-only.
4. **Reproducible Public Builds & Checksums:** Official x64 binaries are compiled transparently from public source via [`.github/workflows/ci-build.yml`](.github/workflows/ci-build.yml) with `SHA256SUMS.txt` verification and governed by [`CODE_SIGNING_POLICY.md`](CODE_SIGNING_POLICY.md).
5. **Strict BYOF Compliance:** STRATUM never bundles third-party modpack CDN credentials or redistributes copyrighted mod files (`tests/Run-WabbajackTests.ps1` `T7`).

## Reporting a Vulnerability

If you discover a security vulnerability (such as path traversal escaping a virtual root, privilege escalation, arbitrary code execution, or unsafe archive extraction):

- **Please do NOT open a public GitHub issue** for unpatched security vulnerabilities.
- Use **GitHub Private Vulnerability Reporting** under the repository's **Security → Advisories → Report a vulnerability** tab at `https://github.com/Stratum-Core-Dev/stratum/security/advisories`.
- Include:
  - STRATUM version / commit hash and Windows build number
  - Minimal reproduction steps or proof-of-concept
  - Affected component (`StratumVFS_x64.dll`, `StratumRun.exe`, `StratumUI.exe`, `StratumPack.exe`)

We aim to acknowledge reports within **48 hours** and publish coordinated fixes with credit (if requested) in the release notes.

## Antivirus False Positives

User-mode VFS engines that detour `ntdll.dll` file syscalls (`NtCreateFile`, `NtQueryDirectoryFile`) can occasionally trigger heuristic warnings before binaries accumulate SmartScreen reputation. If your antivirus flags an official release:
1. Verify the file's `SHA-256` hash against the GitHub Release's `SHA256SUMS.txt`.
2. Report the false positive via a GitHub Issue including the AV vendor, signature version, and exact detection name so we can submit the signed/reproducible binary for vendor analysis.
