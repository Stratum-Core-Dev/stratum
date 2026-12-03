#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::engines {

struct ScriptExtenderSpec {
    bool supported = false;
    std::string engineId;
    std::string name;             // "F4SE" | "SKSE64" | "SFSE" | "xNVSE" | "RED4ext" | "BLSE" | "OBSE64"
    std::string nexusDomain;      // "fallout4" | "skyrimspecialedition" | "starfield" | "newvegas" | "cyberpunk2077" | "mountandblade2bannerlord" | "oblivionremastered"
    uint64_t nexusModId = 0;      // Verified Nexus mod ID
    std::string loaderExeRel;     // e.g. "f4se_loader.exe", "skse64_loader.exe", "bin\\Win64_Shipping_Client\\Bannerlord.BLSE.Standalone.exe", "" for proxy-only RED4ext
    std::string proxyDllRel;      // e.g. "red4ext\\RED4ext.dll" for RED4ext
    std::string runtimeDllPrefix; // e.g. "f4se_", "skse64_", "sfse_", "nvse_", "obse64_"
    std::string pluginSubdirRel;  // e.g. "F4SE\\Plugins", "SKSE\\Plugins", "red4ext\\plugins"
    bool versionPinnedDll = false;// true for F4SE/SKSE64/SFSE/OBSE64 whose DLL encodes target game version (e.g. skse64_1_6_1170.dll)
};

struct RuntimeIssue {
    std::string severity; // "error" | "warning" | "info"
    std::string code;     // "SE_MISSING" | "SE_VERSION_MISMATCH" | "GAME_VERSION_MISMATCH" | "ADDRLIB_MISSING" | "BANNERLORD_DLLS_BLOCKED" | "GAME_DIR_MISSING"
    std::string action;   // "install_se" | "unblock_dlls" | "open_nexus_se" | "none"
    std::string title;
    std::string detail;
};

struct RuntimePreflightReport {
    bool ok = true;
    bool readyToLaunch = true;
    std::string engineId;
    std::wstring gameDir;
    std::wstring mainExePath;
    std::wstring effectiveLauncherExe;

    std::string gameVersion;           // Semantic version: "1.10.163.0", "1.6.1170.0", "2.5", "1.2.12.54620"
    std::string gameFileVersion;       // Raw PE FileVersion
    std::string storefront;            // "Steam" | "GOG" | "Custom"
    std::string collectionGameVersion; // From manifest\collection.json info.gameVersions[0]
    std::string addressLibVersion;     // Detected from SKSE/F4SE Address Library .bin

    std::string seName;
    std::string seNexusDomain;
    uint64_t seNexusModId = 0;
    std::string seNexusUrl;
    bool canAutoInstallSe = false;

    std::string seLocation = "missing"; // "game_root" | "vfs_layer" | "missing"
    std::wstring seLayerPath;
    std::string seVersion;
    std::string seTargetGameVersion;    // Parsed from skse64_1_6_1170.dll -> "1.6.1170"
    bool seRequired = false;
    uint32_t sePluginCount = 0;
    bool seMatchesGame = true;
    bool versionMatchesExpected = true;

    uint32_t bannerlordBlockedDllCount = 0;
    std::vector<RuntimeIssue> issues;
};

struct SeInstallResult {
    bool ok = false;
    std::string state;           // "DONE" | "AUTH_REQUIRED" | "PREMIUM_REQUIRED" | "ERROR"
    std::string seName;
    uint64_t modId = 0;
    uint64_t fileId = 0;
    std::string fileName;
    std::string version;
    std::string nexusUrl;
    std::wstring installedDir;
    std::wstring stagedLoaderExe;
    bool mountedInVfs = false;
    bool copiedToGameRoot = false;
    std::string message;
    std::string error;
};

// Retrieve built-in official Script Extender specification for an engineId
ScriptExtenderSpec GetScriptExtenderSpec(const std::string& engineId);

// Check whether two dotted version strings match (e.g. "1.6.1170.0" matches "1.6.1170", "2.5" matches "2.5.0.0")
bool VersionsMatchSemantic(const std::string& a, const std::string& b);

// Parse game version encoded in a Script Extender runtime DLL filename (e.g. "skse64_1_6_1170.dll" -> "1.6.1170")
std::string ExtractTargetVersionFromSeDll(const std::string& dllFileName, const std::string& prefix);

// Inspect a profile's game binary, Script Extender, Address Library, collection target version & Bannerlord DLL locks
RuntimePreflightReport InspectProfileRuntime(const std::wstring& workspaceRoot,
                                             const std::string& engineId,
                                             const std::wstring& gameDir,
                                             const std::wstring& profileDir,
                                             const std::wstring& profilePath);

// Pick the best matching file from a Nexus /files.json response for a given game version + storefront
bool SelectBestSeFileFromJson(const std::string& filesJsonBody,
                              const ScriptExtenderSpec& spec,
                              const std::string& gameVersion,
                              const std::string& storefront,
                              uint64_t& outFileId,
                              std::string& outFileName,
                              std::string& outVersion,
                              std::string& outError);

// 1-click download, extract, unwrap and mount the exact matching Script Extender for this profile!
bool AutoInstallScriptExtender(const std::wstring& workspaceRoot,
                               const std::string& engineId,
                               const std::wstring& gameDir,
                               const std::wstring& profileDir,
                               const std::wstring& profilePath,
                               bool installToGameRoot,
                               SeInstallResult& outResult,
                               const std::string& customApiHost = "");

// Strip NTFS :Zone.Identifier Alternate Data Streams from all Bannerlord module DLLs (.NET CLR 0x80131515 fix!)
uint32_t UnblockBannerlordModuleDlls(const std::wstring& rootDir);

} // namespace stratum::engines
