# STRATUM Benchmarks & Methodology

This document records the exact hardware, software conditions, reproducible synthetic harnesses, and live real-world measurements behind every performance claim in `README.md`.

All measurements are reported transparently — including cold-cache and real-time antivirus effects — with zero cherry-picking.

---

## 1. Test Machine & Environment

| Component | Specification |
|---|---|
| **OS** | Windows 11 Pro x64 (`Build 26300`) |
| **CPU** | AMD Ryzen 5 7500F (6C / 12T, 3.7 GHz base, High Performance plan) |
| **RAM** | 32 GB DDR5 (`31.61 GB` usable) |
| **GPU** | NVIDIA GeForce RTX 4070 (12 GB VRAM), `1920×1080` Borderless |
| **Storage** | Kingston NV3 2 TB NVMe (`SNV3S2000G`, `~2,806 MB/s` sequential read, NTFS) |
| **Antivirus** | Microsoft Defender Real-Time Protection active (default OS protection) |

---

## 2. Reproducible Synthetic Benchmark (Run on Your Own PC)

Anyone can reproduce our synthetic 300-mod / 6,008-file stress harness locally in ~5 seconds using:

```powershell
powershell -ExecutionPolicy Bypass -File .\tests\Run-StratumTests.ps1
```

**Latest Verified Results (`2026-12-03`, Release `-O2`, clean build):**
- **SHM v2 Index Build (`300` layers, `6,011` virtual entries, `6` dirs):** `13.71 ms` (`SHM = 451 KB`)
- **`B5` — 5,000 positive stat lookups across 300 layers:** `19.45 ms` (**`3.89 µs / lookup`**)
- **`B6` — 5,000 negative BA2-probe misses across 300 layers:** `4.78 ms` (**`0.96 µs / lookup`** — zero-syscall RAM negative cache)
- **`B7` — 50 merged directory scans across sparse subdir (`5/300` mods):** `1.03 ms` (**`0.021 ms / scan`** — `g_roDirCache`)

---

## 3. Live Real-World Benchmark #1 — Skyrim Special Edition (`4,007` Mods / `295 GB`)

- **Date:** `2026-12-03`
- **Game & Setup:** The Elder Scrolls V: Skyrim Special Edition (`1.5.970` + `SKSE64` + ENB)
- **Scale:** `4,007` active mod layers, `1,071` active plugins, `214,078` virtual files (`295 GB`) mounted Zero-Copy (`0 MB` duplicated)
- **Method:** Identical mod folders & load order on the same NVMe drive; stopwatch started on pressing Launch/Play, split at Game Window appearance, Shaders/Splash appearance, and Main Menu interactive state. Both managers measured under warm Windows file/Defender cache (back-to-back runs on the same session).

| Startup Stage | Mod Organizer 2 (USVFS) | STRATUM `v1.2.16` | **STRATUM `v1.2.17+` (Turbo VFS v2)** | Delta vs MO2 |
|---|---:|---:|---:|---:|
| **12-Thread SHM v2 Indexing (`4,007` layers)** | — | `1,590.7 ms` | **`510.4 ms`** | Zero-Copy (`32.1 MB` SHM) |
| **Press Start → Game Window** | `20.44 s` | `16.84 s` | **`10.66 s`** | **`−9.78 s` (1.92× faster)** |
| **Press Start → Shaders / Splash** | `46.05 s` | `44.65 s` | **`34.52 s`** | **`−11.53 s` (−25%)** |
| **Press Start → Main Menu (1st run)** | `1:17.39` | `1:15.10` | **`1:02.75`** | **`−14.64 s`** |
| **Press Start → Main Menu (warm run)** | `1:13.36` | — | **`0:59.04`** | **`−14.32 s`** |

---

## 4. Live Real-World Benchmark #2 — Fallout 4 (`1,276` Mods / `318 GB`) & Defender Analysis

- **Date:** `2026-12-03`
- **Game & Setup:** Fallout 4 (`1.10.163.0` standalone Stock Game + `F4SE 0.6.23` + `161` F4SE DLL plugins + `Addictol v1.6.0` + `ENB v0.501`)
- **Scale:** `1,276` active mod layers + `1` Root Builder layer (`1,277` layers), `1,032` active plugins (`0` missing masters), `162,602` indexed virtual files (`317.97 GB`), `36` Stock Game `.ba2` archives (`11` natively compiled by STRATUM's clean-room `BTDX v1` packer).

### Millisecond VFS Telemetry (`[STRATUM_VFS_PERF]`)
To isolate STRATUM VFS overhead from OS kernel / antivirus overhead, we instrumented `StratumVFS_x64.dll` with `QueryPerformanceCounter` splitting user-mode VFS logic (`vfsLogicMs`) from raw Windows `NtCreateFile`/`NtOpenFile`/`NtQueryAttributesFile` kernel calls (`ntKernelMs`) across **231,181 intercepted syscalls**:

| Metric (Exact Same `231,181` Syscalls) | Cold Defender Sync Scan (NTFS) | Without Synchronous Scan Penalty | Notes |
|---|---:|---:|---|
| Intercepted NT syscalls (`create/open/attr/dir`) | `231,181` | `231,181` | `112,237` resolved in RAM (`baseNegHits`, 0 disk I/O) |
| **STRATUM VFS C++20 logic (`vfsLogicMs`)** | **`0.94 s`** (`944 ms`) | **`0.84 s`** (`841 ms`) | **1.4% of total launch time** |
| **Windows NTFS + Filter Stack (`ntKernelMs`)** | `83.42 s` (`83,422 ms`) | **`5.31 s`** (`5,310 ms`) | Independent PowerShell `File.Open` test proved `3.1–5.1 ms/file` synchronous Defender scan on cold loose `.nif`/`.dds`/`.ini`/`.xml` vs `0.067 ms/file` on `.ba2` |
| **Total Launch Time (Click Play → Main Menu)** | `2:25` (`145 s`) | **`1:01`** (`61 s`) | Remaining `~54.8 s` is Creation Engine loading `1,032` plugins + `161` F4SE DLLs + ENB shaders |

### Engineering Takeaways (Zero Antivirus Exclusions!)
STRATUM **never** recommends weakening antivirus protection or adding mod folders to Defender exclusions. Instead, the telemetry above directly drove three clean-room, security-preserving architectural features:
1. **Turbo VFS v3 — 16-Thread `Async Hyper-Prewarm` + Self-Learning `boot_hotset.idx` + `SHM v3` Zero-Syscall Metadata Cache (`v1.4.0-beta`):**
   - **Root Cause Proven on `2,400` Real Cold OmenRim Mod Files (`2026-12-04`, outside all exclusions, Windows Defender 100% ON):**
     - `800` cold files on **1 thread** (how `SkyrimSE`/`Fallout4`/SKSE/F4SE/MO2 load): `4,034.3 ms` (**`5.043 ms/file`** → `+75.6 s` stall on 15,000 files!).
     - `800` cold files via **16-thread Read-Only Pre-Warm (`Open + Read 4KB`)**: `347.7 ms` (**`0.435 ms/file`** — **11.6× faster wall time** because `MsMpEng.exe` is multi-threaded across all CPU cores!).
     - Subsequent **1-thread game read** on the same `800` files: **`18.5 ms` (`0.023 ms/file` — 219× faster!)** because Microsoft Defender legitimately cached each clean verdict in its NTFS FCB Stream Context.
   - **4,007-Mod OmenRim VFS Probe (`%TEMP%`, outside all exclusions):**
     - `Data\*` (`2,002` entries across `4,007` layers): `90.0 ms` (`SHM v2`) → **`9.38 ms`** (`SHM v3` zero-syscall RAM directory merge, **9.6× faster**).
     - `SKSE\Plugins\*` (`537` entries): `4.8 ms` → **`0.64 ms`** (**7.5× faster**).
     - `1,000× GetFileAttributes[Ex]`: **`992 / 1,000` (99.2%)** answered directly from `SHM v3` RAM (`0` kernel syscalls, `1.75 ms`).
     - Opening `600` real mod files (`400` Data + `200` SKSE) while 16-thread `Async Hyper-Prewarm` ran in background (`5,760` cold files warmed in `2.6 s` at `~2,200 files/s`): `2,767 ms` → **`40.02 ms`** (`ntKernelMs`: `2,746 ms → 17 ms`).
   - **Live Real-Gameplay Verification on Skyrim SE OmenRim (`4,007` mods / `214,078` files / `295 GB`, `2026-12-04`, ZERO AV exclusions):**
     - **Before (`v1.3.0`, SHM v2):** `1:40` with Windows Defender active vs `0:55` excluded (`+45 s` Defender penalty).
     - **After (`v1.4.0`, Turbo VFS v3):** **`1:01` with Windows Defender 100% active == `1:01` with antivirus off (`0.0 s` antivirus penalty!)** (`585,493` NT syscalls, `200,405` `shmAttrHits` + `72,863` `baseNegHits`, `20,645` learned `boot_hotset.idx` files, `24,000` warmed in `12.06 s`, `vfsLogicMs = 0.955 s`).
     - **After (`v1.5.0-beta`, Turbo VFS v3.1 — raised `32,768` hotset cap + skipping redundant broad `Wave 2` once trained hotset >= 4,000):** **`0:49` (`49 s`) to Main Menu with Windows Defender 100% active and ZERO exclusions** — **`−51 s` faster than `1:40` before Turbo VFS v3 and `−28 s` faster than MO2 USVFS (`1:17`)!** Live telemetry: `[STRATUM_PREWARM] hotset=15459 wave=292 queued=15751 warmed=15751 threads=16 elapsedMs=78` (`15,751` trained boot files warmed in **`78 ms`**!).
2. **Non-Destructive Turbo Archive Compiler (`Loose → Native BA2 / BSA v105`):** packs static loose assets (`.nif`, `.bgsm`, `.hkx`, `.wav`, `.fuz`, `.pex`, etc.) into a handful of native game archives (`0.067 ms` open latency even under full real-time antivirus scanning) while hiding loose duplicates via zero-copy SHM `hide_file=` whiteouts and keeping source mods 100% immutable.
3. **Official Windows 11 Dev Drive (`ReFS`) Diagnostics:** detects Microsoft's official Dev Drive volume state (`FSCTL_QUERY_PERSISTENT_VOLUME_STATE` / `PERSISTENT_VOLUME_STATE_DEV_VOLUME`), where Windows Defender remains **100% enabled** in Microsoft's asynchronous Performance Mode without any exclusions.
