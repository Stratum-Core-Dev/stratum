# STRATUM — Multi-Engine Mod Management Platform & Native C++20 VFS Engine

<p align="center">
  <strong>Clean-Room C++20 x64 Virtual File System • Multi-Engine Architecture (14+ Games & Growing) • Zero-Copy Profiles • CAS Delta Engine</strong><br/>
  <a href="https://stratum-core.com"><strong>Official Website (stratum-core.com)</strong></a> •
  <a href="https://github.com/Stratum-Core-Dev/stratum/releases"><strong>Downloads & Releases</strong></a> •
  <a href="#supported-games--real-verification-status"><strong>Verification Status</strong></a> •
  <a href="#support-development-"><strong>Buy Me a Coffee ☕</strong></a> •
  <a href="#russian--описание-на-русском"><strong>Русская версия</strong></a>
</p>

> **Active Beta (`v1.3.0-beta`):** STRATUM is in **active beta development** — I am continuously testing it across real games, improving performance, and expanding modular engine support via JSON adapters. Bug reports, live game test reports, locale translations, and new game definitions in `engines/catalog.json` are warmly welcome!

---

## Philosophy: Free Forever for Everything Local

STRATUM is built for the modding community with zero dark patterns:

- **100% Free Forever for all local features:** everything that runs on your PC without server costs — the entire `StratumVFS v2` core, all game adapters, Zero-Copy MO2/Vortex migration, User Fork & Clean Test Mode, Time Machine snapshots, Zero-Copy profile cloning, Deep Crash Radar, per-profile display/config isolation, local BYOF `.wabbajack` + Octodiff, Nexus Collections Autopilot, and all 8 UI languages — is **free and open-source forever** (`$0`, zero ads, zero Overwolf, zero artificial speed caps).
- **100% Clean-Room & Auditable:** written from scratch in native C++20 x64 with **zero** code from MO2/USVFS, Vortex, or Wabbajack, and **zero** network calls inside `StratumVFS_x64.dll`.
- **Zero-DMCA Architecture:** STRATUM never hosts, bundles, or redistributes third-party games or mods. Your base game directory and Windows `Documents` stay **100% untouched**.

---

## Supported Games & Real Verification Status

STRATUM currently ships with **14 games across 8 game engine families** — and the list will keep growing (any new game can be added declaratively in `engines/catalog.json` without recompiling).

We believe in **radical honesty** about what has already been live-tested in real gameplay versus what is currently verified only by automated VFS/adapter tests:

| Status | Game | Game Engine | What Was Actually Verified |
|---|---|---|---|
| **✅ Live-Verified** | **The Elder Scrolls V: Skyrim Special Edition** (`1.5.970` + `SKSE64` + ENB) | Creation Engine | **Real gameplay:** `4,007` active mod layers, `1,071` plugins, `214,078` virtual files (`295 GB`), stable `60 FPS`, all isolated INIs + `plugins.txt` redirected (`[DOCS_HIT]`), borderless + High DPI lock verified. |
| **✅ Live-Verified** | **Fallout 4** (`1.10.163.0` + `F4SE 0.6.23` + ENB / DLSS) | Creation Engine | **Real gameplay:** `1,276` active mod layers (+ Root Builder), `1,032` plugins, `161` virtual F4SE DLL plugins, `162,602` virtual files (`318 GB`), native `CreateBSA -> BTDX v1` Stock Game packing, isolated `.fos`/`.f4se` saves, Cyrillic `OneDrive\Документы` support, `[DOCS_HIT]` verified. |
| **✅ Live-Verified** | **Cyberpunk 2077** (`RED4ext` / `archive\pc\mod` / `r6`) | REDengine 4 | **Real gameplay:** large Nexus collection mounted directly over Game Root (`0 B` written to game folder), `RED4ext` DLL loading, `.archive` priority & conflict scan, `modlist.txt`, isolated `UserSettings.json` config seeding (skipping `ManualSave-*`). |
| **✅ Live-Verified** | **Mount & Blade II: Bannerlord** (`BLSE`) | TaleWorlds Engine | **Real launch:** `2,679` virtual files in `StratumVFS_x64.dll`, `SubModule.xml` DAG load order, `LauncherData.xml`, `.NET CLR` DLL auto-unblock, multi-process child VFS inheritance. |
| **🧪 Adapter & Config Tested** | **Baldur's Gate 3** (`modsettings.lsx`), **The Witcher 3** (`user.settings`), **S.T.A.L.K.E.R. 2** (`GameUserSettings.ini`), **Starfield** (`SFSE`) | Divinity Engine 4 / REDengine 3 / Unreal Engine 5 / Creation Engine 2 | Automated Steam VDF discovery, profile creation, load-order round-trip (`modsettings.lsx`, `plugins.txt`), and isolated config seeding (skipping saves/crashes). *Live gameplay testers welcome!* |
| **📋 Catalog Beta** | **Fallout: New Vegas**, **Oblivion Remastered**, **Hogwarts Legacy**, **Kingdom Come: Deliverance II**, **Elden Ring**, **Stardew Valley** | Creation / UE4-5 / CryEngine / FromSoftware / MonoGame (SMAPI) | Defined in `engines/catalog.json` with isolated config/save roots & storefront auto-discovery. *Needs live community testing!* |

---

## Real-World Benchmarks & Methodology

Full hardware specifications, measurement methodology, cold vs warm cache / antivirus analysis, and reproducible synthetic benchmark instructions (`tests/Run-StratumTests.ps1`) are documented in **[`docs/BENCHMARKS.md`](docs/BENCHMARKS.md)**.

Summary from live tests on Windows 11 (`Ryzen 5 7500F` / `RTX 4070` / `32 GB RAM` / `NVMe`, `2026-12-03`):
- **Skyrim SE (`4,007` mods / `1,071` plugins / `214,078` files / `295 GB`, warm cache):** `510 ms` SHM v2 indexing, `10.66 s` to game window (vs `20.44 s` MO2 USVFS), **`0:59.04`** to Main Menu (`1:02.75` 1st run vs `1:13.36` / `1:17.39` MO2 USVFS).
- **Fallout 4 (`1,276` mods / `1,032` plugins / `161` F4SE DLLs / `162,602` files / `318 GB`):** `StratumVFS_x64.dll` overhead (`vfsLogicMs`) measured at **`0.84–0.94 s`** across `231,181` intercepted NT syscalls (`112,237` resolved in RAM via zero-syscall negative cache); **`1:01`** total launch without synchronous loose-file AV scanning (`2:25` under cold synchronous NTFS scanning — addressed cleanly without AV exclusions via **Turbo Archive Compiler** & **Windows 11 Dev Drive**).

---

## Core Architecture (4 Native C++20 x64 Components)

| Component | Purpose |
|---|---|
| **`StratumVFS_x64.dll`** | Clean-room x64 NT-syscall Copy-on-Write VFS (`NtCreateFile`, `NtOpenFile`, `NtQueryDirectoryFile[Ex]`, `NtQueryAttributesFile`, `NtSetInformationFile`, `CreateProcessInternalW`) with SHM v2 `O(log N)` binary-search index, immutable RAM directory cache (`g_roDirCache`), zero-syscall Overwrite fast-filter, deferred APC child injection, and automatic CRT `_setmaxstdio` unlock (`8192`). |
| **`StratumRun.exe`** | Multithreaded SHM v2 index builder, suspended process injector, Windows Job Object (`--wait-tree`), ephemeral Script Extender mounting, `--clean-base` Save Shield, `--lock-borderless` + `HIGHDPIAWARE` display stabilizer, and session forensics. |
| **`StratumPack.exe`** | Multithreaded hardware-CNG `SHA-256` Content-Addressed Storage (CAS) compiler (`~2.85 GB/s`), NTFS `--hardlink` deployment, `--repair` self-healing verifier, and binary delta engine (`diff` / `apply-delta`). |
| **`StratumUI.exe`** | Native Win32 + WebView2 desktop platform with **Player** and **Architect** modes, multi-profile tabs, 8 full UI languages (`EN`, `RU`, `DE`, `PL`, `FR`, `ES`, `JA`, `ZH-CN`), hardware telemetry, and non-destructive config editing. |

---

## Key Capabilities

- **Universal Isolated Profile & Config Seeding:** copies existing user display/graphics/controls configs (`.ini`, `.json`, `.settings`, `.lsx`, `.cfg`, `.toml`) into isolated per-profile folders across all supported engines while skipping saves, caches, and load orders — full Cyrillic & `OneDrive\Документы` support.
- **1-Click Zero-Copy Migrator (MO2 & Vortex):** imports existing Mod Organizer 2 and Vortex setups strictly read-only with `0 MB` mod duplication.
- **User Fork + Clean Test Mode:** layer your own mods cleanly above any mod setup without breaking updates; toggle `--clean-base` with automatic Save Shield (`_CleanTest`) for clean diagnostics.
- **Deep Crash Radar & Engine Doctor:** attributes crash logs (`Buffout 4`, `Crash Logger SSE`, `RED4ext`, `StratumAbort`) directly to the owning VFS mod; detects and fixes Creation Engine plugin/BA2 limits before launch; includes a non-destructive **Turbo Archive Compiler** (`Loose -> BA2 / BSA v105`) and official **Windows 11 Dev Drive (ReFS)** diagnostics (zero antivirus exclusions required).
- **Nexus Collections Autopilot + BYOF `.wabbajack` + Octodiff:** clean-room `fomod/ModuleConfig.xml` installer with FOMOD memory, in-memory `BSDIFF40` & streaming `OCTODELTA` patching, and 8-language Nexus translation finder.
- **Reproducible CI & Security Policy:** built transparently via GitHub Actions (`.github/workflows/ci-build.yml`); see [`CODE_SIGNING_POLICY.md`](CODE_SIGNING_POLICY.md).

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

- **Статус: активная бета (`v1.2.20-beta`).** Мы постоянно развиваем платформу, тестируем её в реальных играх и расширяем список поддерживаемых движков и игр.
- **Все локальные функции — 100% БЕСПЛАТНО НАВСЕГДА:** всё, что работает на вашем ПК без серверных затрат (ядро `StratumVFS v2`, все адаптеры игр, Zero-Copy импорт MO2/Vortex, User Fork / Clean Test Mode, Time Machine, клонирование профилей, Crash Radar, фиксация экрана/DPI, BYOF `.wabbajack`, автопилот коллекций Nexus, 8 языков интерфейса) — **полностью бесплатно и с открытым кодом**, без рекламы, Overwolf и ограничений скорости.
- **Поддерживаемые игры и честный статус проверки** *(14 игр на 8 семействах движков, список постоянно расширяется через `engines/catalog.json`)*:
  - **✅ Проверено вживую в реальной игре (4 игры, 3 разных движка):**
    - **The Elder Scrolls V: Skyrim Special Edition** (*Creation Engine*, `1.5.970` + `SKSE64` + ENB) — `4 007` модов, `1 071` плагин, `214 078` файлов (`295 ГБ`): старт окна **`10,66 с`** (vs `20,44 с` MO2), главное меню **`0:59,04`** (vs `1:13,36–1:17,39` MO2), индексация **`510 мс`**, `0 МБ` дублирования.
    - **Fallout 4** (*Creation Engine*, `1.10.163.0` + `F4SE` + ENB/DLSS) — `300+` модов, `44` виртуальных F4SE-плагина, `48 618` файлов, кириллица `OneDrive\Документы`, изолированные сейвы и фиксация окна без рамки.
    - **Cyberpunk 2077** (*REDengine 4*, `RED4ext` / `archive\pc\mod` / `r6`) — крупный набор модов смонтирован напрямую поверх корня игры (`0 байт` в папке игры), `RED4ext`, порядок `.archive` и изоляция `UserSettings.json`.
    - **Mount & Blade II: Bannerlord** (*TaleWorlds Engine*, `BLSE`) — `2 679` виртуальных файлов, `SubModule.xml` DAG, `LauncherData.xml`, авто-разблокировка `.NET CLR` DLL.
  - **🧪 Проверено автотестами адаптеров и изоляции конфигов (ищем живых тестеров!):**
    - **Baldur's Gate 3** (*Divinity Engine 4*), **The Witcher 3** (*REDengine 3*), **S.T.A.L.K.E.R. 2** (*Unreal Engine 5*), **Starfield** (*Creation Engine 2*).
  - **📋 Каталожная бета (`engines/catalog.json`, ждём отзывы игроков):**
    - **Fallout: New Vegas**, **Oblivion Remastered**, **Hogwarts Legacy**, **Kingdom Come: Deliverance II**, **Elden Ring**, **Stardew Valley**.
- **Официальный сайт и загрузки:** [https://stratum-core.com](https://stratum-core.com)
- **Поддержать разработку на кофе ☕:** добровольная поддержка через **[GitHub Sponsors](https://github.com/sponsors/BocharovES)** или **[Patreon](https://www.patreon.com/StratumCoreDev)** *(все локальные функции навсегда бесплатны)*.
- **Лицензия:** **GNU AGPLv3** (открытый исходный код; для коммерческих / закрытых White-Label решений доступно коммерческое лицензирование через [stratum-core.com](https://stratum-core.com)).
