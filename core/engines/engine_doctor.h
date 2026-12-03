#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::engines {

struct EngineLimitsReport {
    bool ok = false;
    bool applicable = false;        // true for Bethesda Creation Engine games (FO4, Skyrim SE, Starfield, FNV)
    bool isBa2Engine = false;       // true for Fallout 4 / Starfield (.ba2 GNRL + DX10 limits)
    std::string engineId;

    // Plugin slot counters
    uint32_t fullPlugins = 0;       // Active non-light ESM + ESP (including vanilla & CC full ESMs)
    uint32_t fullPluginLimit = 254;
    uint32_t lightPlugins = 0;      // Active .esl + 0x0200-flagged ESM/ESP
    uint32_t lightPluginLimit = 4096;
    uint32_t safeAutoEslCandidates = 0; // Active full .esp plugins 100%-safe to flag 0x0200 (<=0xFFF, >=0x800, no CELL/WRLD/Voice/FaceGeom)

    // Archive counters
    uint32_t ba2MainCount = 0;      // Active visible BTDX GNRL .ba2 archives
    uint32_t ba2MainLimit = 256;
    uint32_t ba2TexCount = 0;       // Active visible BTDX DX10 .ba2 archives
    uint32_t ba2TexLimit = 255;
    uint32_t bsaCount = 0;          // Active .bsa archives (Skyrim SE / FNV)
    uint32_t hiddenBa2Count = 0;    // .ba2 archives currently virtual-hidden via StratumVFS hide=

    // Native unlocker & CRT status
    bool hasNativeBa2Unlocker = false; // Addictol / Buffout 4 / Archive Limit Breaker detected in F4SE\Plugins
    std::string nativeUnlockerName;
    bool maxStdioUnlocked = true;      // Always unlocked to 8192 inside StratumVFS_x64.dll!

    bool needsDoctorFix = false;       // Hard engine ceiling exceeded without native unlocker
    bool canDoctorFix = false;         // VFS Auto-Fix can reduce full ESPs or BA2 counts right now
};

struct EngineDoctorFixOptions {
    bool fixAutoEsl = true;
    bool offloadMainBa2 = true;
    bool mergeTexBa2 = true;
    bool forceBa2FixEvenWithUnlocker = false; // true when user explicitly clicks "Auto-Fix via VFS" button!
    uint32_t targetMainBa2Cap = 245;
    uint32_t targetTexBa2Cap = 245;
    uint32_t targetFullPluginCap = 250;
};

struct EngineDoctorFixResult {
    bool ok = false;
    uint32_t eslFlaggedCount = 0;
    uint32_t mainBa2Offloaded = 0;
    uint32_t mainFilesExtracted = 0;
    uint32_t texBa2Merged = 0;
    uint32_t texBatchesCreated = 0;
    EngineLimitsReport after;
    std::string error;
    std::vector<std::string> notes;
};

// Fast (<25 ms) Pre-Flight Engine Limits & BA2/Plugin Telemetry Scanner
EngineLimitsReport InspectEngineLimits(const std::wstring& profileDir,
                                       const std::wstring& profilePath,
                                       const std::wstring& gameDataDir,
                                       const std::string& engineId);

// Clean-room C++20 4-Module Pre-Flight Engine Doctor:
//   Module 1: Unpacks smallest mod Main.ba2 (BTDX GNRL + RFC1950 zlib) into CAS cache at exact mod layer priority + hides .ba2 via VFS
//   Module 2: Zero-recompression splices mod Textures.ba2 (BTDX DX10 raw chunks) into StratumBatch_XX - Textures.ba2 + dummy .esl + hides sources
//   Module 3: _setmaxstdio(8192) is active automatically inside StratumVFS_x64.dll across ucrtbase/msvcr110/msvcrt
//   Module 4: Safe Auto-ESL (0x0200) in mods_patches\_StratumLightFlags (guards <=0xFFF, >=0x800, no CELL/WRLD, no Voice/FaceGeom)
EngineDoctorFixResult RunEngineDoctorAutoFix(const std::wstring& workspaceRoot,
                                             const std::wstring& profileDir,
                                             const std::wstring& profilePath,
                                             const std::wstring& gameRootDir,
                                             const std::wstring& gameDataDir,
                                             const std::string& engineId,
                                             const EngineDoctorFixOptions& opts);

// Reverts all VFS BA2 offloads, merged StratumBatch_XX texture archives, and hide=*.ba2 masks cleanly (0 mod files touched!)
bool ResetEngineDoctorBa2Fixes(const std::wstring& profileDir,
                               const std::wstring& profilePath,
                               const std::wstring& gameDataDir);

// Standalone clean-room BTDX GNRL unpacker & BTDX DX10 zero-recompression batch splicer (exposed for direct unit/E2E testing!)
bool UnpackGnrlBa2ToDir(const std::wstring& ba2Path,
                        const std::wstring& outDir,
                        uint32_t& outFilesExtracted,
                        std::string& outError);

bool MergeDx10Ba2Archives(const std::vector<std::wstring>& srcBa2PathsHighToLow,
                          const std::wstring& outBa2Path,
                          uint32_t& outTexturesMerged,
                          std::string& outError);

} // namespace stratum::engines
