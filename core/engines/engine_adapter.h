#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace stratum::engines {

struct LoadOrderEntry {
    std::string name;      // e.g. "Unofficial Fallout 4 Patch.esp", "my_retex.archive", or BG3 UUID/Name
    bool enabled = true;
    int orderIndex = 0;
};

struct BannerlordModuleMeta {
    std::string id;
    std::string name;
    std::string version;
    bool official = false;
    bool multiplayerOnly = false;
    std::vector<std::string> dependedModules;     // Must load BEFORE this module
    std::vector<std::string> loadAfterThis;       // Modules that must load AFTER this module
    std::wstring moduleDir;
};

bool ParseBannerlordSubModuleXml(const std::wstring& subModuleXmlPath, BannerlordModuleMeta& outMeta);
std::vector<BannerlordModuleMeta> SortBannerlordModules(const std::vector<BannerlordModuleMeta>& modules);

struct EngineToolHint {
    std::string exeLow;       // lowercase filename e.g. "fo4edit.exe", "witcherscriptmerger.exe"
    std::string displayName;  // human-readable display name
    std::string category;     // "xEdit" | "BodySlide" | "ScriptMerger" | "UE4SS" | "ModEngine2" | ...
    std::string defaultArgs;
};

struct DetectedGameInfo {
    std::string engineId;           // fallout4 | skyrimse | cyberpunk2077 | bg3 | palworld | valheim ...
    std::string displayName;        // "Fallout 4", "Skyrim Special Edition", "Cyberpunk 2077", "Baldur's Gate 3"
    std::string shortTag;           // FO4 | SSE | CP77 | BG3
    std::string engineFamily;       // Creation Engine | REDengine 4 | Unreal Engine 5 | Unity / BepInEx
    std::string archetype;          // creation | unreal | unity | redengine | re_engine | divinity | taleworlds | fromsoftware | paradox | cryengine | monogame | generic
    std::string loadOrderFormat;    // bethesda_plugins_txt | redengine_modlist | bg3_modsettings_lsx | ue_paks | unity_bepinex | re_pak | paradox_dlc_load | line_list
    std::string modsMountRel;       // "Data" | "" (game root) | "Mods" | "BepInEx\\plugins" | ...
    uint32_t steamAppId = 0;
    std::string gogGameId;
    bool detected = false;
    std::string storefront;         // "Steam" | "GOG" | "Custom" | ""
    std::wstring installDir;
    std::wstring launchExePath;
    std::string exeVersion;         // e.g. "1.10.163.0"
    bool scriptExtenderFound = false;
    std::string scriptExtenderName; // "F4SE" | "SKSE64" | "RED4ext" | "BG3SE" | "SMAPI" | "UE4SS"
    bool isFlagship = false;        // true for v1.0 native flagships, false for JSON catalog adapters
    std::vector<std::string> crashParsers;
};

class IEngineAdapter {
public:
    virtual ~IEngineAdapter() = default;

    virtual std::string Id() const = 0;
    virtual std::string DisplayName() const = 0;
    virtual std::string ShortTag() const = 0;
    virtual std::string EngineFamily() const = 0;
    virtual std::string Archetype() const { return "generic"; }
    virtual std::string TweakProfile() const { return Archetype(); }
    virtual std::vector<EngineToolHint> KnownTools() const;
    virtual std::string LoadOrderFormat() const = 0;
    virtual std::string ModsMountRelative() const = 0; // "Data" for Bethesda, "" for CP2077 root, "Mods" for BG3
    virtual uint32_t SteamAppId() const = 0;
    virtual std::string GogGameId() const = 0;
    virtual std::string ScriptExtenderName() const = 0;
    virtual std::vector<std::string> ProcessNames() const = 0;
    virtual std::vector<std::string> CrashParsers() const = 0;

    // Resolve primary game binary & optional script extender inside installDir
    virtual bool ValidateInstallDir(const std::wstring& dir,
                                    std::wstring& outMainExe,
                                    std::wstring& outPreferredLauncher,
                                    bool& outSeFound) const = 0;

    // Build complete isolated .stratum profile text for this engine's exact directory architecture
    virtual std::string BuildStratumProfile(const std::string& profileName,
                                            const std::wstring& profileDir,
                                            const std::wstring& gameDir,
                                            const std::vector<std::wstring>& initialLayers = {}) const = 0;

    // Parse & write native load order file for this engine
    virtual std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const = 0;
    virtual bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const = 0;

    // Path inside profileDir where this engine's isolated load order file resides
    virtual std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const = 0;
};

// Registry of all supported engine adapters (native v1.0 flagships + data-driven engines/catalog.json!)
std::vector<std::unique_ptr<IEngineAdapter>> CreateAllAdapters(const std::wstring& workspaceRoot = L"");
std::unique_ptr<IEngineAdapter> CreateAdapterById(const std::string& engineId, const std::wstring& workspaceRoot = L"");
std::vector<EngineToolHint> DefaultToolsForArchetype(const std::string& archetype);
std::string InferEngineIdFromVirtualPath(const std::string& virtualRootUtf8);

// Live Windows Storefront Auto-Discovery (Steam libraryfolders.vdf + .acf, GOG Registry, Epic Games Manifests, Custom Paths)
std::vector<std::wstring> DiscoverSteamLibraryRoots(const std::wstring& overrideSteamRoot = L"");
bool FindSteamGameByAppId(uint32_t appId, const std::vector<std::wstring>& steamLibs, std::wstring& outInstallDir);
bool FindGogGameById(const std::string& gogId, std::wstring& outInstallDir);
bool FindEpicGameByAdapter(const IEngineAdapter& adapter, std::wstring& outInstallDir);
std::wstring ResolveProfilesRoot(const std::wstring& workspaceRoot);
std::map<std::string, std::wstring> LoadCustomGamePaths(const std::wstring& workspaceRoot);
std::string ReadPeFileVersion(const std::wstring& exePath);
std::string ReadPeProductVersion(const std::wstring& exePath);
std::string DetectSemanticGameVersion(const std::string& engineId, const std::wstring& gameDir, const std::wstring& mainExe);

// Discover all supported engines on this machine (optionally honoring custom Steam root for testing)
std::vector<DetectedGameInfo> DiscoverAllGames(const std::wstring& workspaceRoot = L"", const std::wstring& overrideSteamRoot = L"");

// Create a ready-to-run isolated .stratum profile on disk for any engine
bool CreateEngineProfileOnDisk(const IEngineAdapter& adapter,
                               const std::wstring& workspaceRoot,
                               const std::string& profileSlug,
                               const std::wstring& gameDir,
                               std::wstring& outProfilePath,
                               std::string& outError);

// Universal engine-agnostic config seeder (all 14 engines: Creation, REDengine, UE4/5, Divinity, CryEngine, etc.):
// Copies small user config files (<=2 MB; .ini/.json/.cfg/.xml/.lsx/.settings/.toml/.vdf/.txt/.yaml) from each
// isolate=1 host virtual folder into the profile's own isolated Documents/AppData folder, skipping saves/logs/caches.
uint32_t SeedIsolatedProfileConfigsFromStratum(const std::string& stratumContent,
                                               bool overwriteExisting = false);

} // namespace stratum::engines
