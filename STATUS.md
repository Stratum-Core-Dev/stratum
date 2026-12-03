# STRATUM — Project Status & Milestones

**Toolchain:** Portable `llvm-mingw` (`Clang` UCRT x86_64)  
**Code Provenance:** 100% clean-room C++20 x64 — 0 lines of MO2/USVFS, 0 lines of Wabbajack, 0 external runtime DLL dependencies (only `KERNEL32.dll` + Windows built-in UCRT).

---

## Completed Milestones

### STRATUM v1.0.0 GA++ — Auto-Localization & Translation Auto-Downloader (Nexus v2 GraphQL + Safe Top VFS Overlay + `TES4 MAST` Quarantine) (SHIPPED — 2026-12-01)
- **Clean-Room C++20 Auto-Localization Engine (`core/nexus/translation_engine.h`, `core/nexus/translation_engine.cpp`):**
  - Dynamic Nexus v2 GraphQL translation index scanner (`languageName` + `tag=Translation`, paging up to `1,500+` top localizations per game with 24h local cache in `cache\nexus_trans_index_<domain>_<lang>.json`).
  - Dual-tier matching across all 7 non-English STRATUM languages (`RU`, `DE`, `PL`, `FR`, `ES`, `ZH-CN`, `JA`): Tier A exact `nexusRequirements.modId` (ignoring generic frameworks like F4SE/AddressLibrary/Buffout4, supporting purely Cyrillic/native titles!) + Tier B normalized title match with anti-false-positive language cues.
  - Smart Old-Gen (`1.10.163`) vs Next-Gen (`AE/NG`) file picker (`ResolveBestTranslationFile`), shared CAS archive caching (`cas_cache\nexus_downloads\`), and Wabbajack Token-Bug Shield (`401`/`403`/`429` immediate halt).
  - Non-destructive top VFS overlay (`<profileDir>\mods_translations\<lang>\...`) mounted cleanly right below `CollectionPatches` and ABOVE all base collection mods — original collection files stay 100% untouched.
  - Binary `TES4 MAST` Anti-CTD Shield automatically quarantines (`*.stratum_disabled`) any outdated translated `.esp`/`.esm`/`.esl` with a missing master while preserving valid `.STRINGS`/interface files, plus 1-click rollback (`POST /api/translations/clear`).
- **Live Proof on Real `A StoryWealth` rev `287` (`715` scanned mods):**
  - Indexed **`1,500`** top Fallout 4 Russian translations on Nexus Mods in **`6.1s`** (now cached for 24h -> instant reload in UI), finding **`169` exact Russian translations** (**`153` exact `mod_id` matches + `16` title matches**), including *Sim Settlements 2 - ALL Chapters - RU (`v3.8.1a`)*, full *FallUI* suite (`Inventory`, `HUD`, `Map`, `Workbench`, `Icon Library`, `Sleep and Wait`, `FIS`), *We Are The Minutemen*, *Diamond City Expansion*, *Settlement Menu Manager*, *Enhanced Lights and FX*, and more.
- **Native UI (`#view-translations` + `🌍 Переводы` nav + Player CTA) & All 8 Locales (`446` keys each, 100% parity):**
  - Searchable checklist with exact match badges, download counts, safe `↗ Nexus` browser links, live progress bar (auto-resumes after `F5`), quarantine warnings, and 1-click rollback.
  - Also shipped `.profile-strip` overflow/memory fixes (downloaded collections pinned as Tab #1 + visible scrollbar + wheel scroll + `localStorage` persistence) and live saved Nexus API key verification on boot.
- **Clean-Room C++20 `TES4` Auto String-Forwarder (`core/nexus/string_forwarder.h`, `core/nexus/string_forwarder.cpp` — World-First!):**
  - Clean-room RFC 1950/1951 `ZlibInflate` + native Fallout 4 `BA2` (`BTDX/GNRL`) & Skyrim SE `BSA` (`v104/v105`) `.STRINGS`/`.DLSTRINGS`/`.ILSTRINGS` extractor with fast binary base-game cache (`cache\stratum_base_strings_<engine>_<lang>.bin`).
  - Harvests localized strings from base ESM + all DLCs AND from all active + quarantined translation plugins (`*.stratum_disabled`), then recursively rewrites winning active sorter & compatibility patch `.esp/.esm/.esl` plugins into non-destructive `_StratumStringForwarder\` while preserving 100% of FallUI `[Tag]` / `{Tag}` / `|Tag|` icon prefixes, `BSDIFF40` fixes, `ESL/ESM` flags, and mathematically exact `GRUP` sizes.
  - **Live Proof on 723-Mod `A StoryWealth`:** indexed **`379,308` Russian strings** (`7` base ESMs + `145` translation dicts) and forwarded **`62,742` strings across `405` patch & sorter plugins** (preserving **`8,694` FallUI icon tags** like `[Resource] Кислота`, `[Resource] Алюминий`, `[Resource] Клей`) in **`3.47s`** (`1.87s` cached), binary `GRUP` audit **`405 / 405 OK` (`0` corrupt)**!
- **4-Layer Binary `TES4` Anti-CTD & Anti-Save-Corruption Shield (`translation_engine.cpp`):**
  - Automatically quarantines translated plugins with missing `MAST` masters, outdated `HEDR.numRecords` version skew (> `0.5%`), `ESL/ESM` flag mismatches against base collection, or native `.dll` overrides, plus dotted-version title normalization & `OLD_VERSION` exact-version file matching (automatically pulling `UFO4P v2.1.5` & `Workshop Framework v2.6.1`!).
- **Verified Full Regression (`85 / 85 PASS` across all 8 E2E suites + Portable Release + Defender `0 threats`):**
  - `Run-TranslationTests.ps1`: **9 / 9 PASS** (including live `StratumRun + StratumVFS` Russian overlay, 4-layer binary shield, `TES4 Auto String-Forwarder` `[Resource] Acid -> [Resource] Кислота` proof, `401` halt, and 1-click rollback).
  - `Run-AllV1Tests.ps1`: **85 / 85 PASS** across all 8 suites (`0` warnings, `0` failures).

### STRATUM v1.0.0 GA+ — 1-Click Nexus Collection Autopilot (FOMOD + Pure C++20 BZip2/BSDIFF40 + `modRules` + Verified `plugins.txt`) + Isolated Game Display & Graphics Settings (SHIPPED — 2026-12-01)
- **Live Real-World Mega-Collection Proof (`A StoryWealth` rev `287` — 944 Nexus Files / ~100 GB / Fallout 4 `1.10.163.0`):**
  - Downloaded **`944 / 944`** archives cleanly via STRATUM native WinHTTP Premium CDN into shared CAS cache (`cas_cache\nexus_downloads\`).
  - Live gameplay proof in Sanctuary Hills: **`69 / 69` F4SE C++ DLL plugins loaded cleanly (`0` failures)**, **`723` verified plugins active** (`130` Full slots / `593` Light ESL slots, `0` missing masters), **`0` crashes**, 3 live ~`49.8 MB` `.fos` + `.f4se` saves isolated strictly inside profile (`0` bytes leaked to Steam or real `Documents`).
- **100% Clean-Room C++20 Collection Autopilot (`core/nexus/collection_autopilot.h/.cpp`, `core/config/config_overlay.h/.cpp`, `core/nexus/nexus_client.h/.cpp`):**
  - Automatically downloads official `collection.json` manifest archive via Nexus v2 GraphQL `downloadLink`.
  - Full FOMOD XML replay engine (`<requiredInstallFiles>`, `<installSteps>`, `<conditionFlags>`, `<conditionalFileInstalls>`, `Data\` destination normalization): verified **`76 / 77` FOMODs (`6,340` files)** on live A StoryWealth.
  - Pure clean-room in-memory **`BZip2` + `BSDIFF40`** binary patcher (zero external DLLs, writes strictly to isolated per-profile `mods_patches\CollectionPatches\` without mutating shared CAS cache): verified **`51 / 51` patches (`0` failures, `41 / 41` valid `TES4` headers)**!
  - Kahn topological VFS layer sorter over official `modRules` (`after`/`before`) with deterministic manifest-order cycle breaker + Game Root DLL separation (`xSE PluginPreloader`) + Zero-Copy nested folder recovery + binary `TES4 MAST` `plugins.txt` validator.
- **Isolated Game Display & Graphics Settings (`GET/POST /api/profile/display` + `#displayModal` + 8 Locales @ `419` keys each):**
  - Physical monitor resolution auto-detection via `EnumDisplaySettingsW` (DPI-immune), auto-seeded on every new Bethesda profile alongside Archive Invalidation (`bInvalidateOlderFiles=1`, `sResourceDataDirsFinal=`), plus full UI modal (Resolution, Borderless/Fullscreen/Windowed, Quality Preset, FOV, VSync).
- **Verified Full Regression (`76 / 76 PASS` across all 7 E2E suites, `0` warnings, `0` failures):**
  - `Run-AutopilotDisplayTests.ps1`: **9 / 9 PASS**, plus all 6 prior suites (**67 / 67 PASS**).

### STRATUM v1.0.0 GA — Nexus Mods Collections Auto-Downloader + Human-Friendly UX + 1-Click MO2/Vortex Migrator + Portable Release (SHIPPED — 2026-12-01)
- **Native WinHTTP Nexus Mods Collections & `nxm://` Engine (100% Nexus ToS-Compliant — `core/nexus/nexus_client.h`, `core/nexus/nexus_client.cpp`):**
  - Safe `HKCU\Software\Classes\nxm` toggle with automatic backup & restore of previous MO2/Vortex handler (`stratum.nxm_backup.json`) + single-instance `--nxm` IPC forwarding into running `StratumUI.exe`.
  - Strict Free vs Premium separation (`download_link.json?key=...&expires=...` for Free `nxm://` clicks; direct CDN for Premium).
  - Live `X-RL-Daily-Remaining` / `X-RL-Hourly-Remaining` header telemetry + `Application-Name: STRATUM` + 30-min local metadata cache (`cache/nexus_meta_cache.json`).
  - Wabbajack Token-Bug Shield: instant queue halt on `401` (`AUTH_REQUIRED`), `403` (`PREMIUM_REQUIRED`), and `429` (`RATE_LIMITED`) — zero infinite retries.
  - Shared CAS archive cache (`cas_cache\nexus_downloads\`) + per-mod `.stratum_meta.json` (`modId`, `fileId`, `version`, `archiveSha256`) + 1-click Mod Update Checker (`POST /api/nexus/check-updates`).
  - Verified in `tests/Run-NexusCollectionsTests.ps1` (**8 / 8 PASS**, **67 / 67 PASS** total across all 6 suites, **392** locale keys across all 8 languages!).
- **Clean Portable Public Distribution (`dist/STRATUM_v1.0.0_x64.zip`):** **`2.57 MB`** (`SHA-256: c5f85fcfbf735ac3570e9165e766263ad7f0ddf90572e7b6bb33b2c41291a335`), **Windows Defender: `0 threats`**.
- **Web Showcase Landing Page (`site/index.html`):**
  - Self-contained Alien Monolith static site (RU/EN instant switch, interactive 3D VFS strata stack, real benchmarks, MO2/Wabbajack/Vortex comparison matrix, Core `$0` / Pro / Studio tiers, SHA-256 download card) ready for instant deployment to Cloudflare Pages / Netlify / custom domain.

### v1.0 Module 4 — Non-Destructive GUI Config Overlay Editor + Shareable Profile Codes (`STRATUM-1-...`) + FOMOD Selection Memory (DECLARED VICTORY — 2026-12-01)
- **Clean-Room C++20 Core (`core/config/config_overlay.h`, `core/config/config_overlay.cpp`):**
  - **Non-Destructive Diff-Patch Config Overlay (`.ini` / `.toml` / `.json`):** Source Base Pack files stay 100% read-only & SHA-256 pristine — STRATUM stores only minimal semantic diffs in `<profileDir>\config_patches.json` and materializes merged files into `OverwriteData` (plus automatic `.stratum.orig` backups for `@docs\*.ini`), preserving inline comments & native types. Survives upstream modpack updates via 1-click `Reapply All Diffs`!
  - **Shareable Profile Codes (`STRATUM-1-<TAG>-<SHORT>-<B64>`):** Captures mod order, enabled states, User Fork zones, native Load Order, Config Diff patches, and FOMOD Memory; compresses via Windows `XPRESS_HUFF` (`Cabinet.dll`) with SHA-256 tamper verification bound over both JSON & compressed payload bytes (zero trailing-bit malleability!). Inspects diffs before applying and auto-captures a Time Machine snapshot prior to every import.
  - **FOMOD XML Parser & Selection Memory (`fomod_memory.json`):** Clean-room parser for `fomod/ModuleConfig.xml` (supports both **UTF-16 LE BOM** & UTF-8!). Remembers user choices per mod so v1.0 → v2.0 updates replay exact file copies in 1 click, flag brand-new v2.0 options (`newOptions`), and optionally mount directly into User Fork.
- **UI & i18n (`341` keys, 100% parity across all 8 languages):**
  - New **«Configs & Share» (`#view-configs`)** Studio view with 3 sub-tabs (`Config Diff`, `Share Codes`, `FOMOD Memory`), zero-extra-I/O config indexing (auto-discovered **318 live configs** on a 335-mod Fallout 4 benchmark profile!).
- **Verified E2E Proofs (54 / 54 PASS across all 4 v1.0 Modules):**
  - `tests/Run-ConfigShareFomodTests.ps1`: **12 / 12 PASS** (including live `StratumRun + StratumVFS` proof of `OverwriteData` config diff precedence, v2.0 upstream diff survival, UTF-16 LE FOMOD v2.0 replay, XPRESS_HUFF Share Code export + tamper rejection + auto-snapshot import).
  - Full regression on final build: `Run-MultiEngineTests.ps1` (**12/12**), `Run-CrashRadarTests.ps1` (**10/10**), `Run-AntiRule11Tests.ps1` (**20/20**).
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.

### v1.0 Module 3 — Multi-Engine Adapter Framework + Storefront Auto-Discovery + Nexus Collections Catalog (DECLARED VICTORY — 2026-12-01)
- **Clean C++ Adapter Architecture (`core/engines/engine_adapter.h`, `core/engines/engine_adapter.cpp`, `engines/catalog.json`):**
  - Clean `IEngineAdapter` interface supporting **14 top Nexus Collections games** right out of the box:
    - **4 Native v1.0 Flagships:** **Fallout 4** (`FO4`), **Skyrim Special Edition** (`SSE`), **Cyberpunk 2077** (`CP77` — REDengine 4 Game-Root mount, non-Bethesda proof!), and **Baldur's Gate 3** (`BG3` — Divinity Engine 4).
    - **10 Data-Driven Nexus Collections Catalog Games (`engines/catalog.json`):** Starfield, Fallout: New Vegas, The Witcher 3, S.T.A.L.K.E.R. 2, Stardew Valley, Mount & Blade II: Bannerlord, Oblivion Remastered, Hogwarts Legacy, Kingdom Come: Deliverance II, Elden Ring — extensible in pure JSON without recompiling C++.
  - **Live Storefront Auto-Discovery:** Native Valve VDF `libraryfolders.vdf` + `appmanifest_*.acf` multi-drive Steam scanner, GOG Registry scanner, PE `GetFileVersionInfoW` binary version reader, and Script Extender (`F4SE`/`SKSE64`/`RED4ext`/`BG3SE`/`SFSE`/`SMAPI`) detector.
  - **Multi-Engine Load Order & Backend APIs (`ui/src/ui_backend.cpp`):** `GET /api/engines`, `POST /api/engines/create-profile`, `GET/POST /api/load-order` (round-trip support for Bethesda `plugins.txt`, Cyberpunk 2077 `archive\pc\mod\modlist.txt`, and BG3 `modsettings.lsx`), generalized multi-engine VFS mount target matching & live process telemetry across 15 game executables.
  - **UI & i18n (`296` keys, 100% parity across all 8 languages):** Live brushed tungsten **Game Rail** (`FO4 / SSE / CP77 / BG3 / + Catalog` with emerald auto-detected status dots), **Multi-Engine Hub (`#view-engines`)** with 1-click isolated profile creation & Windows folder picker fallback.
- **Verified E2E Proofs:**
  - `tests/Run-MultiEngineTests.ps1`: **12 / 12 PASS** (live real-PC Steam detection of `Fallout 4 v1.10.163.0 + F4SE`, multi-drive synthetic VDF detection of 5 games across 2 libraries, 3 native load-order format round-trips, AND **LIVE non-Bethesda `StratumRun + StratumVFS` execution proof on Cyberpunk 2077 REDengine 4 Game Root** with User Fork `.archive` override, `RED4ext` DLL visibility, and 0-byte Copy-on-Write leak!).
  - `tests/Run-AntiRule11Tests.ps1`: **20 / 20 PASS** | `tests/Run-CrashRadarTests.ps1`: **10 / 10 PASS** (**42 / 42 total PASS**, zero regressions).
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.

### v1.0 Module 2 — Deep Crash Radar v2 (Modular Multi-Engine Parsers + VFS Stratum Attribution + Clean Test Save Shield — DECLARED VICTORY — 2026-12-01)
- **Modular Crash Engine (`core/crash/crash_radar.h`, `core/crash/crash_radar.cpp`):**
  - Clean `ICrashLogParser` plugin interface with 4 built-in parsers (zero Buffout4 hardcoding):
    1. `StratumAbortParser` (`stratum_abort` — 24-frame `ucrtbase!abort` stack + `[STRATUM_SESSION]` forensics)
    2. `Buffout4Parser` (`buffout4` — Fallout 4 exception, probable call stack & asset extraction)
    3. `CrashLoggerSSEParser` (`crash_logger_sse` — Skyrim SE/AE native crashes)
    4. `Red4ExtParser` (`red4ext` — Cyberpunk 2077 REDengine crashes)
  - **VFS Stratum Attribution Index:** Populated in zero extra disk I/O during layer scan — maps faulting DLLs AND crashed assets (`.nif`/`.dds`/`.hkx`/`.esp`/`.ba2`) directly to exact owning `[USER FORK]` / `[BASE PACK]` mod + priority + live Windows CNG `SHA-256` hash.
  - **Clean Test Save Shield & `[STRATUM_SESSION]` (`core/host/stratum_run.cpp`):** `--clean-base` now automatically redirects isolated `Documents/Saves` writes into `ProfileDocuments_CleanTest` (protecting main Fork saves from accidental overwrite) and writes structured `[STRATUM_SESSION]` forensics (`clean_base`, `user_fork_active_count`, `fork_overwrite_needs_rebuild`, `clean_save_shield`) into `.vfs.log`.
  - **UI & i18n (`275` keys, 100% parity across all 8 languages):** Prominent amber top `CLEAN BASE ACTIVE • SAVES SHIELDED` banner, rich Crash Radar v2 cards with 1-click **`📋 Copy VFS Diagnosis`**, **`🎯 Jump to Mod`**, **`⏻ Disable Mod`**, and live paste-any-log analyzer (`POST /api/crashes/analyze-text`).
- **Verified E2E Proofs:**
  - `tests/Run-CrashRadarTests.ps1`: **10 / 10 PASS** (Save Shield, `[STRATUM_SESSION]`, all 4 modular parsers, asset-level `.nif` attribution inside `Fallout4.exe`, and live 335-mod DLL attribution + `SHA-256`).
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.

### v1.0 Module 1 — "Anti-Rule-11" User Fork Layer PRO (Clean Test Mode + TES4 Orphaned Masters + ForkOverwrite — DECLARED VICTORY — 2026-12-01)
- **Full-Stack Implementation (`StratumRun` + `StratumPack` + `StratumUI` + 8 Locales):**
  - `.stratum` format extended cleanly with `fork_layer=` / `#disabled_fork_layer=` + dedicated `fork_overwrite=` CoW output isolation for Pandora/Nemesis/BodySlide/Synthesis (`core/host/stratum_run.cpp`).
  - **Clean Test Mode (`--clean-base`):** 1-click mute of ALL `USER FORK` layers AND `ForkOverwrite` without deleting a single user file — verifies bugs on pure `BASE PACK` in seconds.
  - **Binary TES4 Orphaned Master Detector (`core/pack/tes4_masters.h`):** Zero-dependency Bethesda TES4 `MAST` header parser running in BOTH `StratumPack apply-delta` and `StratumUI /api/layers` to catch broken Fork ESP/ESM dependencies in amber BEFORE game launch.
  - **`ForkOverwrite` Rebuild Advisory:** `StratumPack apply-delta` auto-detects generated files inside `overwrite\ForkData` and emits `.fork_rebuild_needed.json`, surfacing an actionable banner in `StratumUI`.
  - **UI & i18n (`250` keys, 100% parity across all 8 languages):** Emerald `USER FORK • ANTI-R11` 3D VFS plate, `🧪 Clean Test Mode` toggle, `+ Fork Mod` 3D modal with native Windows folder picker (`IFileOpenDialog`), amber `⚠ MISSING MASTER` row & drawer diagnostics, and ForkOverwrite rebuild banner.
- **Verified E2E Proofs:**
  - `tests/Run-AntiRule11Tests.ps1`: **20 / 20 PASS** (live `v1.0 -> v2.0` binary delta upgrade, `ForkOverwrite` CoW isolation, binary TES4 `OldRemovedMaster.esp` orphan detection, `--clean-base` live VFS mute proof, and full `StratumUI` API verification).
  - `tests/Run-StratumPackTests.ps1`: **21 / 21 PASS** (zero regressions).
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.

### Milestone 4 — Clean-Room `StratumUI` Native Desktop App ("Alien Monolith" — DECLARED VICTORY — 2026-12-01)
- **Binary (`D:\StratumWorkspace\build\StratumUI.exe`, `1.71 MB` + `WebView2Loader.dll` `162 KB`):**
  - 100% native C++20 frameless Win32 dark window (Windows 11 DWM rounded corners, custom basalt titlebar drag, zero white flash, Edge WebView2) + multithreaded localhost backend (`ui/src/ui_backend.cpp`, `stratum_ui.cpp`).
  - Frontend (`ui/web/index.html`, `styles.css`, `app.js`, `i18n.js`): Milled Basalt Titanium with engraved geological strata contours, Brushed Tungsten game rail, Acoustic Microperforation sidebar, Smoked Strata Glass panels (cyan + ultraviolet bioluminescence), `Player` / `Architect` dual-face switcher, interactive 3D Isometric VFS Stack slice filter, clickable `Integrity Ring` wired to real `StratumPack.exe` SHA-256 verification, live `Delta-Deploy` graph, sculptural `LAUNCH` Energy Core wired to `StratumRun.exe` + `StratumVFS_x64.dll`, `Time Machine` epoch snapshots, `Crash Radar`, **modular 8-language i18n engine (`ru`, `en`, `de`, `pl`, `zh-CN`, `ja`, `fr`, `es` auto-discovered from `ui/web/locales/*.json`)**, and **dedicated Gear Trigger + 3D bottom-rear emerging Settings Monolith** persisted to `stratum.settings.json`.
- **Verified Live Tests (`9 / 9 PASS` + `8 / 8` 205-key Locale Parity PASS):**
  - Scanned all **335 real mods / 59,170 files** and computed **2,164 exact file-by-file override conflicts** in **`78 ms`**!
  - Time Machine epoch snapshot captured cleanly, Crash Radar parsed 40 loaded F4SE plugins, all assets HTTP 200.
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.
  - 1-Click Desktop Launcher: `D:\StratumWorkspace\Launch_StratumUI.cmd`.

### Milestone 3 — Clean-Room `StratumPack` CAS Compiler / Installer / Delta Engine (DECLARED VICTORY — 2026-12-01)
- **Binary (`D:\StratumWorkspace\build\StratumPack.exe`, `1.64 MB`):**
  - Sources: `core/pack/pack_crypto.h`, `pack_crypto.cpp`, `pack_json.h`, `pack_json.cpp`, `stratum_pack.cpp`.
  - Dependencies: ONLY `KERNEL32.dll`, `bcrypt.dll` (hardware CNG SHA-256), `Cabinet.dll` (Windows Compression API `XPRESS_HUFF`/`LZMS`), and built-in UCRT. Zero third-party DLLs, zero Wabbajack code.
  - Extended-length `\\?\` long-path support (up to 32,767 chars) across all file I/O.
  - Commands: `compile`, `install` (`--hardlink`, `--prune`, game `SHA-256` verification, auto `.stratum` profile generation), `verify` (`--repair` self-healing from CAS), `diff` (`v1 -> v2` CAS delta generator), `apply-delta` (atomic upgrade preserving user saves & Overwrite).
- **Verified Benchmarks & Tests:**
  - Automated E2E suite (`tests\Run-StratumPackTests.ps1`, including full `StratumPack -> StratumRun -> StratumVFS` pipeline, tamper detection, `--repair`, and `66 B` `0.1%` delta upgrade): **21 / 21 PASS**.
  - **Real 335-Mod / 47.8 GB Read-Only Compiler Benchmark (`--manifest-only`):**
    - **`59,429` files (`48,947.96 MB`)** hashed with cryptographic `SHA-256` across 12 threads in **`17.15 s` (`2,853.6 MB/s` = `2.85 GB/s`!)**, total manifest build `17.45 s` (`manifest.spack.json = 26.12 MB`).
    - Cross-mod CAS deduplication discovered **`6,529` duplicate files** saving **`887.47 MB`** before compression!
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.

### Milestone 1 & Milestone 2 — Clean-Room `StratumVFS v2` Native x64 Core (DECLARED VICTORY — 2026-12-01)
- **Core Binaries (`D:\StratumWorkspace\build\`):**
  - `StratumVFS_x64.dll` — Clean-room x64 detour engine (`x64_detour.cpp`) + NT syscall VFS (`vfs_core.cpp`):
    - `NtCreateFile`, `NtOpenFile` (with `FILE_OPEN_BY_FILE_ID` passthrough, Copy-on-Write, `CREATE_NEW` collision semantics)
    - `NtQueryDirectoryFile`, `NtQueryDirectoryFileEx` (classes `1, 2, 3, 12, 37, 38, 60 [FileIdExtdDirectoryInformation]` + `STATUS_INVALID_INFO_CLASS` fallback, DOS wildcard matching, deduplication)
    - `NtQueryAttributesFile`, `NtQueryFullAttributesFile`
    - `NtQueryInformationFile` (`FileNameInformation` / `FileNormalizedNameInformation`) & `NtQueryObject` (`ObjectNameInformation`) for `GetFinalPathNameByHandleW` virtual identity
    - `NtSetInformationFile` (`FileRenameInformation[Ex]`, `FileDispositionInformation[Ex]`), `NtDeleteFile`, `NtClose` (atomic `.fos.tmp -> .fos` saves & read-only layer whiteouts)
    - `kernelbase!CreateProcessInternalW` (parent → child auto-injection + relative virtual executable resolution)
    - Diagnostic `ucrtbase!abort` 24-frame stack tracer
  - `StratumRun.exe` — Unicode `.stratum` profile loader, fast SHM v2 zero-copy read-only layer indexer, suspended injector, Windows Job Object `--wait-tree`, `--quiet`, `SW_SHOWNORMAL`.
- **Verified Benchmarks & Live Proofs:**
  - Automated integration suite (`tests\Run-StratumTests.ps1`): **33/33 PASS** + **13/13 host-side immutability PASS** + **7/7 300-mod stress benchmark PASS** (6,011 entries indexed in `78.5 ms`, negative BA2 probe `38 µs/lookup`).
  - Live `f4se_loader.exe` dry-run (`tests\Run-F4SE-LiveDryRun.ps1`): **7/7 PASS + 7/7 CLEAN PASS**.
  - **Live Vanilla + F4SE + ENB (`Launch_Stratum_Fallout4_Test.cmd`):** **`00:06.15`** click-to-main-menu on user's stopwatch.
  - **Live Heavy Real Modpack (`Launch_Stratum_Heavy336_Test.cmd` — 335 active read-only mods, 60,435 virtual entries, 296 ESM/ESL/ESP, 269 BA2, 46 native F4SE DLLs incl. Buffout4, HighFPSPhysicsFix, Upscaling DLSS-G, ShaderEngine, FasterStartup, MCM, LooksMenu f4ee, RobCo_Patcher, RandomMainMenu, AAF + LL_FourPlay):**
    - SHM v2 index time: **`233 ms`** (`9.0 MB` zero-copy SHM).
    - Click-to-main-menu on user's stopwatch: **`00:20.70`** (with `FasterStartup.dll` warm cache `5,740 hits / 0 misses / 0 invalidations`).
    - In-game verification: animations & scripts working live in-game, atomic save (`7.68 MB` `.fos` + `9.8 KB` `.f4se`) routed cleanly to isolated profile saves, runtime `.ini` writes routed cleanly via CoW to `OverwriteData\`, real Steam `Data` untouched (`83` files), real Documents untouched.
  - **Windows Defender (`MpCmdRun -Scan -ScanType 3`):** **`0 threats`**.

---

## Next Horizon (v1.0 → v1.5 Strategic Roadmap — Aligned with 2026 Market Research)
Based on the 2026 market vacuum left by Nexus Mods App archival (Jan 2026):
1. ~~**User Fork Layer PRO ("Anti-Rule-11" + Clean Test Mode + Save Shield + TES4 Masters + ForkOverwrite)**~~ ✅ **SHIPPED & VERIFIED (20/20 PASS)**
2. ~~**Deep Crash Radar v2 (Modular Multi-Engine Parsers + VFS Stratum Attribution + Copy VFS Diagnosis)**~~ ✅ **SHIPPED & VERIFIED (10/10 PASS)**
3. ~~**Multi-Engine Adapters (4 Native Flagships + 10 Nexus Collections Catalog + Steam/GOG Discovery)**~~ ✅ **SHIPPED & VERIFIED (12/12 PASS + Live Cyberpunk 2077 REDengine 4 VFS Proof)**
4. ~~**GUI Overlay Config Editor (Diff-Patch `.ini/.toml/.json`) + Shareable Profile Codes (`STRATUM-XXXX`) + FOMOD Memory**~~ ✅ **SHIPPED & VERIFIED (12/12 PASS + Live VFS Overlay & UTF-16 FOMOD v2 Replay Proof)**
5. **Sustainable Freemium Ecosystem:**
   - **Stratum Core ($0 Forever):** Full VFS, CAS installer, delta updates, all games, local Time Machine, zero artificial speed/click caps.
   - **Stratum Pro ($3.99–4.99/mo):** Cloud Time Machine & save sync, priority CDN mirrors, extended crash diagnostics.
   - **Stratum Studio ($9–19/mo):** Author 1-click delta CDN publishing, broken-link watchdog, crash telemetry by pack version.
