# STRATUM — Independent Virtual Filesystem & Mod Management Platform

> **Code Provenance:** 100% clean-room original C++20 x64 code (0 lines from MO2/USVFS, 0 lines from Wabbajack/Vortex).
> **License:** GNU AGPLv3 (with Commercial Licensing available for closed/White-Label distributions).

---

## 1. Mission
Build a completely independent Windows game mod manager, virtual filesystem core (`StratumVFS`), and Wabbajack-class content-addressed modpack delivery/compiler platform (`Stratum.CAS` + `Stratum.App`) capable of running heavily modded Bethesda titles (starting with Fallout 4 OldGen 1.10.163 + F4SE 0.6.23, 350+ mods) and expanding to Skyrim SE/AE, Starfield, and other PC games.

---

## 2. Core Components

### A. `StratumVFS` — Clean-Room Native C++20 Virtual Filesystem (`core/vfs/`)
- **`StratumVFS_x64.dll`** (native Windows x64 DLL, zero external runtime dependencies, compiled with portable `llvm-mingw` clang++):
  - **Shared-Memory Virtual Tree (`Local\StratumVFS_<session>`):** flat, lock-free read-only snapshot built once by `StratumHost` mapping arbitrary host directories into arbitrary virtual roots with explicit priority order.
  - **Multi-Root Virtualization (fixes both "missing mods" AND "missing profiles/saves"):**
    1. `<GameDir>\Data` ← stacked mod layers (`mods/<Mod1>..mods/<ModN>`) + shared layers (e.g. `VoiceRU`) + writable `Overwrite`
    2. `%LOCALAPPDATA%\Fallout4` ← `Profiles\<Profile>\AppData\` (`plugins.txt`, `loadorder.txt`, `DLCList.txt`)
    3. `%USERPROFILE%\Documents\My Games\Fallout4` ← `Profiles\<Profile>\Documents\` (`Fallout4.ini`, `Fallout4Prefs.ini`, `Fallout4Custom.ini`, `Saves\`)
  - **Complete Native NT API Hook Surface (`ntdll.dll`):**
    - `NtCreateFile` (virtual path resolution + Copy-on-Write routing to `Overwrite` / Profile writable root)
    - `NtOpenFile` (virtual path resolution + virtual directory handle tracking)
    - `NtQueryDirectoryFile` **and** `NtQueryDirectoryFileEx` (merged, deduplicated, case-insensitive sorted directory enumeration across all stacked mod layers + real base directory)
    - `NtQueryAttributesFile` & `NtQueryFullAttributesFile`
    - `NtQueryInformationFile` (consistent virtual path reporting)
    - `NtSetInformationFile` (safe rename/delete inside `Overwrite` without touching real game or read-only mod dirs)
    - `NtClose` (clean teardown of virtual directory enumeration state)
    - `CreateProcessInternalW` / `NtCreateUserProcess` (automatic suspended injection into child processes such as `f4se_loader.exe -> Fallout4.exe`)
  - **Structured Live Diagnostics (`stratum-vfs.log`):** configurable verbosity to trace every open, directory merge, CoW write, and child handoff.
- **`StratumRun.exe` (`core/host/`):** standalone CLI runner & injector that compiles the VFS map, creates the shared-memory section, starts target executable suspended, injects `StratumVFS_x64.dll`, resumes, and waits for process tree exit.

### B. `Stratum.Overlay` — Optional Zero-Inject Atomic NTFS Hardlink Backend (`core/overlay/`)
- Implements the same `IStratumRuntime` contract for same-drive NTFS installs:
  - SHA-256 snapshot of vanilla game root before projection
  - Multi-threaded hardlink projection (50,000 files in ~1.5s, 0 extra disk bytes, 0 DLL injection)
  - Transactional rollback journal with crash recovery

### C. `Stratum.CAS` — Content-Addressed Modpack & Delta Engine (`core/cas/`)
- Global SHA-256 blob vault (`Vault\sha256\`) shared across all profiles (eliminates 30–60 GB duplication across modpacks)
- Cryptographically signed manifests (`Ed25519` / `RSA-PSS`) + delta updates + resumable HTTP Range downloads
- Strict separation between **Official Modpack Layer** and **Player Custom Mods Layer**
- Built-in **Modpack Compiler** (`Stratum.Compiler`) to generate signed manifests & deltas directly from a staging mod folder

### D. `Stratum.App` — Modern Desktop Manager UI (`app/`)
- Mod & plugin list with drag-and-drop ordering, real-time file-overwrite conflict matrix, dependency graph, archive installer (`.zip/.7z/.rar`), profile/save manager, and 1-click modpack catalog.

---

## 3. Incremental Milestones
1. **M1 — `StratumVFS` Clean-Room Core & Automated Test Suite:**
   - Build `StratumVFS_x64.dll` + `StratumRun.exe` + `StratumTests.exe` with `llvm-mingw` (`Clang` C++20)
   - Pass automated tests: multi-layer priority override, `NtQueryDirectoryFile` + `NtQueryDirectoryFileEx` merged listing, Copy-on-Write to `Overwrite`, `Documents`/`AppData` profile isolation, and parent→child process inheritance!
2. **M2 — Real Creation Engine + Script Extender Live Trial:**
   - Run real `f4se_loader.exe -> Fallout4.exe` / `skse64_loader.exe -> SkyrimSE.exe` against a sandboxed test profile with real `.esp/.esl`, `.ba2`, loose assets, Script Extender `.dll` plugins, custom INI, and isolated `Saves\`.
   - Verify 100% of mods, plugins, and saves load cleanly in-game; verify Defender reports 0 threats!
3. **M3 — `Stratum.CAS` Vault + Compiler + `Stratum.App` Desktop UI.**
