#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stratum::engines {

struct TurboArchiveStatus {
    bool ok = false;
    bool applicable = false;        // true for Fallout 4 (BTDX v1) & Skyrim SE/AE (BSA v105)
    bool active = false;            // true when _StratumTurboPack is built & wired into .stratum
    bool stale = false;             // true if active mod layers changed since compilation
    bool includeTextures = false;
    std::string engineId;
    std::string archiveFormat;      // "BA2 (BTDX v1)" or "BSA (v105)"

    uint32_t packedFiles = 0;
    uint32_t archivesCreated = 0;
    uint64_t packedBytes = 0;

    // Live estimate (optional, filled when scanLoose == true)
    uint32_t looseMainFiles = 0;
    uint64_t looseMainBytes = 0;
    uint32_t looseTexFiles = 0;
    uint64_t looseTexBytes = 0;
    uint64_t freeDiskBytes = 0;
};

struct TurboArchiveBuildOptions {
    bool includeTextures = false;   // Default false: packs ~80% of loose files (meshes/materials/anims/audio/scripts) in ~1/6th disk space
    uint64_t maxChunkBytes = 0;     // 0 = engine default (3.5 GB for BA2, 1.75 GB for BSA v105)
    uint64_t minFreeMarginBytes = 10ULL * 1024 * 1024 * 1024; // Keep at least 10 GB free on target drive
};

struct TurboArchiveBuildResult {
    bool ok = false;
    uint32_t packedFiles = 0;
    uint32_t mainFilesPacked = 0;
    uint32_t texFilesPacked = 0;
    uint32_t skippedFiles = 0;
    uint32_t archivesCreated = 0;
    uint64_t totalBytesWritten = 0;
    double elapsedSec = 0.0;
    std::string error;
    TurboArchiveStatus status;
};

using TurboProgressCb = std::function<void(uint32_t done, uint32_t total, const std::string& phase)>;

// Bit-exact Bethesda archive hashes (verified against official Fallout 4 BA2 & Skyrim SE BSA v105)
uint32_t CalcBa2HashA(const std::string& s);
uint64_t CalcBsa105HashA(const std::string& stem, const std::string& ext);

// Inspect current Turbo Archive status (and optionally count eligible loose files)
TurboArchiveStatus InspectTurboArchiveStatus(const std::wstring& profileDir,
                                             const std::wstring& profilePath,
                                             const std::wstring& gameDataDir,
                                             const std::string& engineId,
                                             bool scanLoose = false);

// Non-destructively compile winning loose static mod assets into native .ba2 / .bsa archives
// in <profileDir>\mods_patches\_StratumTurboPack\ + VFS hide_file whiteout mask (0 mod files modified!)
TurboArchiveBuildResult BuildTurboArchivePack(const std::wstring& profileDir,
                                              const std::wstring& profilePath,
                                              const std::wstring& gameDataDir,
                                              const std::string& engineId,
                                              const TurboArchiveBuildOptions& opts,
                                              const TurboProgressCb& progressCb = nullptr,
                                              const std::atomic<bool>* cancelFlag = nullptr);

// Cleanly remove _StratumTurboPack, hide_file= mask, and StratumTurbo_*.esp entries (100% lossless revert!)
bool ClearTurboArchivePack(const std::wstring& profileDir,
                           const std::wstring& profilePath,
                           const std::wstring& gameDataDir);

} // namespace stratum::engines
