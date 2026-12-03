#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::nexus {

struct CollectionAutopilotResult {
    bool ok = false;
    bool manifestFound = false;
    uint32_t fomodApplied = 0;
    uint32_t fomodTotal = 0;
    uint32_t fomodFilesCopied = 0;
    uint32_t bundledMounted = 0;
    uint32_t manualExtracted = 0;
    uint32_t patchesApplied = 0;
    uint32_t patchesFailed = 0;
    uint32_t nestedLayersRecovered = 0;
    uint32_t rootLayersMounted = 0;
    uint32_t dataLayersTotal = 0;
    uint32_t modRulesResolved = 0;
    uint32_t pluginsEnabled = 0;
    uint32_t pluginsFullSlots = 0;
    uint32_t pluginsEslSlots = 0;
    uint32_t lightFlagsSynced = 0;
    uint32_t translationsQuarantined = 0;
    uint32_t stringsForwarded = 0;
    uint32_t pluginsDroppedMissingMaster = 0;
    bool customIniWritten = false;
    std::string error;
    std::vector<std::string> warnings;
};

struct GameDisplaySettings {
    bool ok = false;
    std::string engineId;
    std::wstring prefsIniPath;
    std::wstring customIniPath;
    std::wstring savesDir;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t nativeWidth = 1920;
    uint32_t nativeHeight = 1080;
    std::string mode = "borderless"; // "borderless" | "fullscreen" | "windowed"
    std::string preset = "high";     // "low" | "medium" | "high" | "ultra"
    bool vsync = true;
    int fov = 80;
    bool looseFilesEnabled = true;
    bool lockBorderless = true;      // Enforce runtime borderless lock + HIGHDPIAWARE in StratumRun
    std::string error;
};

// Pure clean-room BZip2 & BSDIFF40 patcher (zero external DLLs!)
bool Bzip2Decompress(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out);
bool ApplyBsdiff40Patch(const std::wstring& oldFilePath,
                        const std::wstring& diffFilePath,
                        const std::wstring& outFilePath,
                        std::string& outError);

// Full 1-click Nexus Collection Autopilot:
// 1. Replays all FOMOD choices from manifest\collection.json (with conditionalFileInstalls)
// 2. Applies all BSDIFF40 .diff binary patches from manifest\patches\ into non-destructive mods_patches\
// 3. Detects Game Root DLL mods (xSE PluginPreloader, etc.) -> mounts in Game Root [root]
// 4. Recovers deeply nested Bethesda mod folders without copying
// 5. Topologically sorts all .stratum layers using official modRules (after/before) + patch-on-top priority
// 6. Generates verified plugins.txt + loadorder.txt (binary TES4 MAST validation) + Fallout4Custom.ini
CollectionAutopilotResult ApplyCollectionAutopilot(const std::wstring& profileDir,
                                                   const std::wstring& profilePath,
                                                   const std::wstring& gameRootDir,
                                                   const std::wstring& gameDataDir,
                                                   const std::wstring& casDownloadsDir,
                                                   const std::wstring& manifestDir,
                                                   const std::string& engineId,
                                                   const std::string& loadOrderFormat);

// Physical monitor resolution via EnumDisplaySettingsW (ignores Windows DPI scaling!)
void DetectNativeMonitorResolution(uint32_t& outWidth, uint32_t& outHeight);

// Read / write per-profile Game Display & Graphics settings (Fallout4Prefs.ini / SkyrimPrefs.ini / Custom.ini)
GameDisplaySettings ReadProfileDisplaySettings(const std::wstring& profileDir,
                                               const std::wstring& gameRootDir,
                                               const std::string& engineId);

bool WriteProfileDisplaySettings(const std::wstring& profileDir,
                                 const std::wstring& gameRootDir,
                                 const std::string& engineId,
                                 const GameDisplaySettings& cfg,
                                 std::string& outError,
                                 const std::wstring& profilePath = L"");

// Auto-initialize clean native resolution + Archive Invalidation when creating a brand-new profile!
void SeedDefaultBethesdaProfileInis(const std::wstring& profileDir,
                                    const std::wstring& gameRootDir,
                                    const std::string& engineId);

// Ensure profile\Documents\Saves exists and normalize foreign isolated sLocalSavePath
// (e.g. __MO_Saves\ or custom __*\ prefixes) to Saves\ (safely migrating existing saves first!).
std::wstring EnsureAndNormalizeProfileSavesDir(const std::wstring& profileDir,
                                               const std::string& engineId);

// Syncs Creation Club / Creations catalog (ContentCatalog.txt, DLCList.txt, UserDownloadedContent.txt)
// from host %LOCALAPPDATA%\<Game> into isolated profile\AppData so Fallout 4 AE / Skyrim AE / Starfield
// never re-download already-installed Creations, and purges redundant/0-byte cc* duplicates from overwrite\Data!
uint32_t SyncBethesdaCreationsCatalog(const std::wstring& profileDir,
                                      const std::wstring& gameDataDir,
                                      const std::string& engineId,
                                      const std::wstring& hostLocalAppDataOverride = L"");

// Non-destructively synchronize ESL Light (0x0200) flags into mods_patches\_StratumLightFlags
// based on collection manifest (plugins.order[].light) and base-mod ESL preservation over translations!
uint32_t SyncProfileLightFlagsOverlay(const std::wstring& profileDir,
                                      const std::wstring& profilePath,
                                      const std::wstring& gameDataDir,
                                      const std::wstring& manifestDir,
                                      const std::string& engineId);

// Fast (<1 ms) check before game launch: returns true if a collection profile needs ApplyCollectionAutopilot
// (e.g. .stratum predates autopilot_schema=2, or new/replaced archives exist in manual_mods\).
bool NeedsPreLaunchCollectionAutopilot(const std::wstring& profileDir,
                                       const std::wstring& profilePath,
                                       const std::wstring& manifestDir);

} // namespace stratum::nexus
