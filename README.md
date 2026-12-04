# STRATUM — Multi-Engine Mod Management Platform & Native C++20 VFS Engine

<p align="center">
  <strong>Clean-Room C++20 x64 Virtual File System • Multi-Engine Architecture (59+ Games & Growing Across 12 Archetypes) • Zero-Copy Profiles • Built-in Tweak Studio & Conflict Patcher</strong><br/>
  <a href="https://stratum-core.com"><strong>Official Website (stratum-core.com)</strong></a> •
  <a href="https://github.com/Stratum-Core-Dev/stratum/releases"><strong>Downloads & Releases</strong></a> •
  <a href="#supported-games--real-verification-status"><strong>Verification Status</strong></a> •
  <a href="#support-development-"><strong>Buy Me a Coffee ☕</strong></a> •
  <a href="#russian--описание-на-русском"><strong>Русская версия</strong></a>
</p>

> **Active Beta (`v1.6.2-beta`):** STRATUM is in **active beta development** — I am continuously testing it across real games, improving performance, and expanding modular engine support via JSON archetypes (`59+` games across `12` engine families). Bug reports, live game test reports, locale translations, and new game definitions in `engines/catalog.json` are warmly welcome!

---

## Philosophy: Free Forever for Everything Local

STRATUM is built for the modding community with zero dark patterns:

- **100% Free Forever for all local features:** everything that runs on your PC without server costs — the entire `StratumVFS v2` core, all game adapters, Zero-Copy MO2/Vortex migration, User Fork & Clean Test Mode, Time Machine snapshots, Zero-Copy profile cloning, Deep Crash Radar, per-profile display/config isolation, local BYOF `.wabbajack` + Octodiff, Nexus Collections Autopilot, and all 8 UI languages — is **free and open-source forever** (`$0`, zero ads, zero Overwolf, zero artificial speed caps).
- **100% Clean-Room & Auditable:** written from scratch in native C++20 x64 with **zero** code from MO2/USVFS, Vortex, or Wabbajack, and **zero** network calls inside `StratumVFS_x64.dll`.
- **Zero-DMCA Architecture:** STRATUM never hosts, bundles, or redistributes third-party games or mods. Your base game directory and Windows `Documents` stay **100% untouched**.

---

## Supported Games & Real Verification Status

STRATUM currently ships with **59+ games across 12 engine archetypes** (`5` native C++ flagship adapters + `54` modular JSON definitions in `engines/catalog.json` — and the list keeps growing without recompiling C++).

I believe in **radical honesty** about what has already been live-tested in real gameplay versus what is currently verified only by automated VFS/adapter/tool tests:

| Status | Game | Game Engine | What Was Actually Verified |
|---|---|---|---|
| **✅ Live-Verified** | **The Elder Scrolls V: Skyrim Special Edition** (`1.5.970` + `SKSE64` + ENB) | Creation Engine | **Real gameplay:** `4,007` active mod layers, `1,071` plugins, `214,078` virtual files (`295 GB`), stable `60 FPS`, all isolated INIs + `plugins.txt` redirected (`[DOCS_HIT]`), borderless + High DPI lock verified. |
| **✅ Live-Verified** | **Fallout 4** (`1.10.163.0` + `F4SE 0.6.23` + ENB / DLSS) | Creation Engine | **Real gameplay:** `1,276` active mod layers (+ Root Builder), `1,032` plugins, `161` virtual F4SE DLL plugins, `162,602` virtual files (`318 GB`), native `CreateBSA -> BTDX v1` Stock Game packing, isolated `.fos`/`.f4se` saves, Cyrillic `OneDrive\Документы` support, `[DOCS_HIT]` verified. |
| **✅ Live-Verified** | **Cyberpunk 2077** (`RED4ext` / `archive\pc\mod` / `r6`) | REDengine 4 | **Real gameplay:** large Nexus collection mounted directly over Game Root (`0 B` written to game folder), `RED4ext` DLL loading, `.archive` priority & conflict scan, `modlist.txt`, isolated `UserSettings.json` config seeding (skipping `ManualSave-*`). |
| **✅ Live-Verified** | **Mount & Blade II: Bannerlord** (`BLSE`) | TaleWorlds Engine | **Real launch:** `2,679` virtual files in `StratumVFS_x64.dll`, `SubModule.xml` DAG load order, `LauncherData.xml`, `.NET CLR` DLL auto-unblock, multi-process child VFS inheritance. |
| **🧪 Adapter, Tweak Studio & Patcher E2E Tested** | **Baldur's Gate 3**, **The Witcher 3**, **S.T.A.L.K.E.R. 2**, **Starfield**, **Palworld**, **Elden Ring** | Divinity 4 / REDengine 3 / Unreal 5 / Creation 2 / FromSoftware | Automated Steam/GOG/Epic discovery, isolated profile config seeding (`Documents`/`Local`/`Roaming`/`LocalLow`), per-archetype VFS tool auto-discovery, Tweak Studio INI/JSON round-trip, and 3-way conflict patching. *Live gameplay testers welcome!* |
| **📋 Catalog v2 Beta (50+ Titles)** | **Creation:** FNV, FO3, Oblivion/Remastered, Morrowind, Skyrim/FO4 VR • **Unreal 4/5:** Hogwarts Legacy, Manor Lords, Ready or Not, TEKKEN 8, Atomic Heart, Expedition 33, Conan Exiles, DRG • **Unity/BepInEx:** Valheim, RimWorld, Subnautica, Hollow Knight, Lethal Company, Risk of Rain 2, Cities: Skylines I & II, KSP, DSP, Sons of the Forest, V Rising, Timberborn • **RE Engine:** RE2/3/4 Remake, RE Village, MH Wilds, MH Rise, Dragon's Dogma 2, DMC 5 • **FromSoftware / Paradox / CryEngine / MonoGame / Generic:** Sekiro, DS3, AC6, Stellaris, HOI4, CK3, KCD I & II, DOS2, Stardew Valley, No Man's Sky, Factorio, Project Zomboid | 12 Engine Archetypes | Declarative `engines/catalog.json` v2 definitions with isolated config/save roots, `%APPDATA%`/`LocalLow` support, per-archetype tools & Tweak Studio schemas. *Needs live community testing!* |

---

## Real-World Benchmarks & Methodology

Full hardware specifications, measurement methodology, cold vs warm cache / antivirus analysis, and reproducible synthetic benchmark instructions (`tests/Run-StratumTests.ps1`) are documented in **[`docs/BENCHMARKS.md`](docs/BENCHMARKS.md)**.

Summary from live tests on Windows 11 (`Ryzen 5 7500F` / `RTX 4070` / `32 GB RAM` / `NVMe`, `2026-12-03` – `2026-12-04`):
- **Skyrim SE (`4,007` mods / `1,071` plugins / `214,078` files / `295 GB`, ZERO antivirus exclusions):**
  - **`0:49` (`49 s`)** to Main Menu on `v1.5.0-beta` (Turbo VFS v3.1, Windows Defender **100% ON**, `15,751` trained `boot_hotset.idx` files prewarmed in **`78 ms`** across 16 threads) — **`−51 s` faster than `1:40` before Turbo VFS v3 and `−28 s` faster than MO2 USVFS (`1:17`)!**
  - Verified **`0.0 s` antivirus penalty** (`1:01` Defender ON == `1:01` AV OFF on cold trained boot; `0.955 s` total `vfsLogicMs` across `585,493` intercepted NT syscalls, `200,405` SHM v3 RAM hits).
- **Fallout 4 (`1,276` mods / `1,032` plugins / `161` F4SE DLLs / `162,602` files / `318 GB`):** `StratumVFS_x64.dll` overhead (`vfsLogicMs`) measured at **`0.84–0.94 s`** across `231,181` intercepted NT syscalls (`112,237` resolved in RAM via zero-syscall negative cache); **`1:01`** total launch without synchronous loose-file AV scanning.

---

## Core Architecture (4 Native C++20 x64 Components)

| Component | Purpose |
|---|---|
| **`StratumVFS_x64.dll`** | Clean-room x64 NT-syscall Copy-on-Write VFS (`NtCreateFile`, `NtOpenFile`, `NtQueryDirectoryFile[Ex]`, `NtQueryAttributesFile`, `NtSetInformationFile`, `CreateProcessInternalW`) with **SHM v3** zero-syscall RAM metadata & 4,000-layer directory merge, lock-free `boot_hotset.idx` recorder, zero-syscall Overwrite fast-filter, deferred APC child injection, and automatic CRT `_setmaxstdio` unlock (`8192`). |
| **`StratumRun.exe`** | Multithreaded **SHM v3** index & metadata builder, **16-thread Async Hyper-Prewarm** engine (eliminates single-threaded cold antivirus stalls with zero AV exclusions), suspended process injector, Windows Job Object (`--wait-tree`), ephemeral Script Extender mounting, `--clean-base` Save Shield, `--lock-borderless` + `HIGHDPIAWARE` display stabilizer, and session forensics. |
| **`StratumPack.exe`** | Multithreaded hardware-CNG `SHA-256` Content-Addressed Storage (CAS) compiler (`~2.85 GB/s`), NTFS `--hardlink` deployment, `--repair` self-healing verifier, and binary delta engine (`diff` / `apply-delta`). |
| **`StratumUI.exe`** | Native Win32 + WebView2 desktop platform with **Player** and **Architect** modes, multi-profile tabs, 8 full UI languages (`EN`, `RU`, `DE`, `PL`, `FR`, `ES`, `JA`, `ZH-CN`), hardware telemetry, and non-destructive config editing. |

---

## Key Capabilities

- **Universal Isolated Profile & Config Seeding:** copies existing user display/graphics/controls configs (`.ini`, `.json`, `.settings`, `.lsx`, `.cfg`, `.toml`) into isolated per-profile folders across all supported engines while skipping saves, caches, and load orders — full Cyrillic & `OneDrive\Документы` support.
- **1-Click Zero-Copy Migrator (MO2 & Vortex):** imports existing Mod Organizer 2 and Vortex setups strictly read-only with `0 MB` mod duplication.
- **User Fork + Clean Test Mode:** layer your own mods cleanly above any mod setup without breaking updates; toggle `--clean-base` with automatic Save Shield (`_CleanTest`) for clean diagnostics.
- **Deep Crash Radar & Engine Doctor:** attributes crash logs (`Buffout 4`, `Crash Logger SSE`, `RED4ext`, `StratumAbort`) directly to the owning VFS mod; detects and fixes Creation Engine plugin/BA2 limits before launch; includes a non-destructive **Turbo Archive Compiler** (`Loose -> BA2 / BSA v105`) and official **Windows 11 Dev Drive (ReFS)** diagnostics (zero antivirus exclusions required).
- **Nexus Collections Autopilot + BYOF `.wabbajack` + Octodiff:** clean-room `fomod/ModuleConfig.xml` installer with FOMOD memory, in-memory `BSDIFF40` & streaming `OCTODELTA` patching, and 8-language Nexus translation finder.
- **Built-in STRATUM Tweak Studio & Native Conflict Patcher (All Engines):** declarative per-archetype tweaker (built-in non-destructive BethINI for Creation, `Engine.ini`/`GameUserSettings.ini` for Unreal 4/5, `UserSettings.json` for REDengine, `BepInEx.cfg` for Unity) + universal 3-way JSON/INI/CFG/YAML merger for all 59+ games and native C++20 binary TES4 `LVLI`/`LVLN`/`LVSP`/`FLST` merger into a 0-slot `ESP-FE` (`StratumMergedPatch.esp`), with 1-click Time Machine rollback.
- **1-Click Batch Direct External Downloader & Gamer-Mods.ru Translation Integration (`v1.6.1-beta`):**
  - **1-Click Batch Direct Downloader (`⬇ Download All Direct` + `✕ Stop`):** sequentially downloads all missing direct external URLs in Nexus Collections (e.g. dozens of GitHub Releases archives like `CBBE` / `BodySlide Meshes`) with live `[idx/total]` MB/s progress and automatic VFS extraction/apply on completion.
  - **Gamer-Mods.ru Russian Translation Search & Built-in Browser Mounting:** supports manual search and active-modlist auto-scan filtered by game category (with 24h local cache), opens selected pages inside STRATUM's persistent-cookie built-in browser routing archives into `translations_dl\`, and mounts downloaded `.zip`/`.7z`/`.rar` packs into `mods_translations\ru\` with automatic string forwarding and ESL flag sync in one click.
- **Tactile Procedural-Texture UI, 4K/HiDPI Scaling & `.7z`/`.rar` Archive Engine (`v1.6.0-beta`):**
  - **Live Chassis Materials & Full-Monolith Game Themes:** switchable 100% offline SVG procedural textures (**Carbon 3K / Brushed Titanium / Geo-Slate**) shining through smoked glass, cursor-reactive specular sheen, and automatic full-monolith accent themes per game (Skyrim Aurora, Bannerlord Molten Gold, Cyberpunk Night City Neon, S.T.A.L.K.E.R. Zone Amber, BG3 Arcane Gold, Fallout 4 Steel Cyan).
  - **Collapsible 3D VFS Panel + Revamped Home & Single-Row Labeled Toolbar:** 1-click collapsible 3D VFS drawer (`+338 px` workspace) with etched SVG plate textures, offline procedural Hero canvas (`0%` idle GPU when inactive) with custom modpack screenshot cover upload, 1-click My Modpacks deck, non-clipping labeled tools ribbon, and a 3-step starter guide for newly created empty modpacks.
  - **Native Per-Monitor 4K / High-DPI Scaling (`100%–300%`) & `.7z`/`.rar` Extraction:** crisp native scaling across 1080p, 1440p, 4K monitors, and 4K TVs (`WM_DPICHANGED` + smart WebView2 auto-fit zoom), plus automatic `7z.exe` / Win11 `tar.exe` extraction for `.7z` and `.rar` releases in Official Tool Hub and `.stratumlist`.
- **Modpack Forge Wizard, Official Tool Hub, Smart Sorter v2 & Native `.stratumlist` Format (`v1.5.0-beta`):**
  - **Modpack Forge (`✨`):** human-friendly 1-click modpack creator across all 59+ games with isolated saves, configs, and recommended Tweak Studio presets.
  - **Official Tool Hub:** 24 open-source modding tools across all 12 archetypes fetched directly from authors' GitHub Releases (SHA-256 verified) and auto-bound into VFS tools or mounted as top layers.
  - **STRATUM Smart Sorter v2 (`⇅`):** streaming binary TES4 FormID conflict graph (`Broad -> Narrow`), Bannerlord `SubModule.xml` DAG, universal file-conflict layer sorter, **Lock Pins (`🔒`)**, **Minimal-Move** topological sort (never scrambles unrelated mods), and human-readable Dry-Run preview with automatic Time Machine backup.
  - **Native `.stratumlist` Format (`📦`):** clean-room Zero-DMCA modpack compiler & Anti-Rule-11 installer/upgrader across all 59+ games with canonical `manifestSha256` tamper verification, `downloads_cache` archive matching, inline config/patch embedding, and 100% preservation of personal `User Fork` layers & saves on upgrades.
- **1-Click External VFS Tools & Drag-and-Drop Priority:** launch `xEdit`, `BodySlide`, `Pandora`, `DynDOLOD`, `Witcher Script Merger`, `WolvenKit`, `ModEngine 2`, `Smithbox`, `RimPy`, `FModel`, or any custom `.exe` cleanly inside `StratumVFS_x64.dll`, and drag-and-drop mod priority effortlessly.
- **Reproducible CI & Security Policy:** built transparently via GitHub Actions (`.github/workflows/ci-build.yml`); OTA manifests signed with ECDSA P-256; see [`CODE_SIGNING_POLICY.md`](CODE_SIGNING_POLICY.md).

---

## Download & Build from Source

- **Official Website & Releases:** [https://stratum-core.com](https://stratum-core.com)
- **Build Requirements (Windows x64):** `llvm-mingw` (`x86_64-w64-mingw32-clang++`, C++20 UCRT) + PowerShell -> run `.\build.ps1`.
- **Format & CLI Specifications:** see [`docs/FORMATS.md`](docs/FORMATS.md).

---

<a id="support-development-"></a>
## Support Development ☕

STRATUM is free and open-source software with zero ads and zero paywalls on local features. If STRATUM saves you time, disk space, or crashes and you'd like to buy the author a coffee to support continued beta development:

- **GitHub Sponsors (one-time & monthly coffee, 0% GitHub fee):** [https://github.com/sponsors/BocharovES](https://github.com/sponsors/BocharovES)
- **Patreon:** [https://www.patreon.com/StratumCoreDev](https://www.patreon.com/StratumCoreDev)

Every star ⭐, bug report, live test on a new game, or cup of coffee helps keep development moving fast!

---

## License & Governance

STRATUM is open-source software licensed under the **GNU Affero General Public License v3.0 (`AGPL-3.0`)**.

- **Open-Source Core (`AGPL-3.0`):** Everything in this repository — `StratumVFS_x64.dll`, `StratumRun.exe`, `StratumPack.exe`, `StratumUI.exe`, all game engine adapters, Turbo Archive Compiler, Migrator, and test suites — is free and open-source under `AGPL-3.0`.
- **Commercial / Dual Licensing Boundary:** Optional commercial licenses are offered solely for organizations or creators who need a closed-source, custom-branded (White-Label) distribution or proprietary hosted backend integration without `AGPL-3.0` source-disclosure obligations. Contact us via [https://stratum-core.com](https://stratum-core.com).
- **Project Documentation & Policies:**
  - Benchmarks & Methodology: [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md)
  - Security Policy: [`SECURITY.md`](SECURITY.md)
  - Code Signing Policy: [`CODE_SIGNING_POLICY.md`](CODE_SIGNING_POLICY.md)
  - Contributing Guide: [`CONTRIBUTING.md`](CONTRIBUTING.md)
  - Third-Party Notices: [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)

---

<a id="russian--описание-на-русском"></a>
## Описание на русском (RU)

**STRATUM** — это мульти-движковая **платформа управления модами** и 100% нативный clean-room **C++20 x64 движок виртуальной файловой системы (`StratumVFS v2`)**.

- **Статус: активная бета (`v1.4.0-beta`).** Я постоянно развиваю платформу, тестирую её в реальных играх и расширяю модульную поддержку движков и игр.
- **Все локальные функции — 100% БЕСПЛАТНО НАВСЕГДА:** всё, что работает на вашем ПК без серверных затрат (ядро `StratumVFS v2`, все 59+ игровых адаптеров, встроенные **Tweak Studio** и **Native Conflict Patcher**, запуск внешних `.exe` в VFS, автосортировка TES4/SubModule, Zero-Copy импорт MO2/Vortex, User Fork / Clean Test Mode, Time Machine, клонирование профилей, Crash Radar, фиксация экрана/DPI, BYOF `.wabbajack`, 4× параллельный автопилот коллекций Nexus, 8 языков интерфейса) — **полностью бесплатно и с открытым кодом**, без рекламы, Overwolf и ограничений скорости.
- **Поддерживаемые игры и честный статус проверки** *(59+ игр по 12 архетипам движков — 5 нативных флагманских адаптеров + 54 в `engines/catalog.json`, список постоянно растёт без перекомпиляции C++)*:
  - **✅ Проверено вживую в реальной игре (4 игры, 3 разных движка):**
    - **The Elder Scrolls V: Skyrim Special Edition** (*Creation Engine*, `1.5.970` + `SKSE64` + ENB) — `4 007` модов, `1 071` плагин, `214 078` файлов (`295 ГБ`): старт окна **`10,66 с`** (vs `20,44 с` MO2), главное меню **`0:59,04`** (vs `1:13,36–1:17,39` MO2), индексация **`510 мс`**, `0 МБ` дублирования.
    - **Fallout 4** (*Creation Engine*, `1.10.163.0` + `F4SE` + ENB/DLSS) — `1 276` модов, `1 032` плагина, `161` виртуальный F4SE-плагин, `162 602` файла (`318 ГБ`), нативная упаковка Stock Game `CreateBSA -> BTDX v1`, кириллица `OneDrive\Документы`, изолированные сейвы и фиксация окна без рамки.
    - **Cyberpunk 2077** (*REDengine 4*, `RED4ext` / `archive\pc\mod` / `r6`) — крупный набор модов смонтирован напрямую поверх корня игры (`0 байт` в папке игры), `RED4ext`, порядок `.archive` и изоляция `UserSettings.json`.
    - **Mount & Blade II: Bannerlord** (*TaleWorlds Engine*, `BLSE`) — `2 679` виртуальных файлов, `SubModule.xml` DAG, `LauncherData.xml`, авто-разблокировка `.NET CLR` DLL.
  - **🧪 Проверено автотестами адаптеров, Tweak Studio и конфликт-патчера (ищем живых тестеров!):**
    - **Baldur's Gate 3**, **The Witcher 3**, **S.T.A.L.K.E.R. 2**, **Starfield**, **Palworld**, **Elden Ring**.
  - **📋 Каталог v2 Бета (50+ игр в `engines/catalog.json`, ждём отзывы игроков):**
    - **Creation / Gamebryo** (FNV, FO3, Oblivion/Remastered, Morrowind, Skyrim/FO4 VR), **Unreal 4/5** (Hogwarts Legacy, Manor Lords, Ready or Not, TEKKEN 8, Atomic Heart, Expedition 33, Conan Exiles, DRG), **Unity/BepInEx** (Valheim, RimWorld, Subnautica, Hollow Knight, Lethal Company, Risk of Rain 2, Cities: Skylines I & II, KSP, DSP, Sons of the Forest, V Rising, Timberborn), **RE Engine** (RE2/3/4 Remake, RE Village, MH Wilds, MH Rise, Dragon's Dogma 2, DMC 5), **FromSoftware / Paradox / CryEngine / MonoGame / Generic** (Sekiro, DS3, AC6, Stellaris, HOI4, CK3, KCD I & II, DOS2, Stardew Valley, No Man's Sky, Factorio, Project Zomboid).
- **Официальный сайт и загрузки:** [https://stratum-core.com](https://stratum-core.com)
- **Поддержать разработку на кофе ☕:** добровольная поддержка через **[GitHub Sponsors](https://github.com/sponsors/BocharovES)** или **[Patreon](https://www.patreon.com/StratumCoreDev)** *(все локальные функции навсегда бесплатны)*.
- **Лицензия:** **GNU AGPLv3** (открытый исходный код; для коммерческих / закрытых White-Label решений доступно коммерческое лицензирование через [stratum-core.com](https://stratum-core.com)).
